#define _POSIX_C_SOURCE 200809L

#include "persistence/snapshot.h"

#include "common/alloc.h"
#include "core/value.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MR_SNAP_PATH_MAX 512u

static char g_default_path[MR_SNAP_PATH_MAX];

mr_status mr_snapshot_set_default_path(const char *path)
{
    size_t len;

    if (path == NULL) {
        g_default_path[0] = '\0';
        return MR_OK;
    }
    len = strlen(path);
    if (len == 0 || len >= sizeof g_default_path) {
        return MR_ERR_LIMIT;
    }
    memcpy(g_default_path, path, len + 1);
    return MR_OK;
}

const char *mr_snapshot_default_path(void)
{
    if (g_default_path[0] == '\0') {
        return NULL;
    }
    return g_default_path;
}

static uint32_t crc_step(uint32_t crc, unsigned char byte)
{
    int bit;

    crc ^= byte;
    for (bit = 0; bit < 8; bit++) {
        if ((crc & 1u) != 0) {
            crc = (crc >> 1) ^ 0xEDB88320u;
        } else {
            crc >>= 1;
        }
    }
    return crc;
}

uint32_t mr_snapshot_crc32(const void *data, size_t len)
{
    const unsigned char *bytes = data;
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;

    if (bytes == NULL && len > 0) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        crc = crc_step(crc, bytes[i]);
    }
    return crc ^ 0xFFFFFFFFu;
}

static int64_t clock_ms(clockid_t clock_id)
{
    struct timespec ts;
    int64_t sec;
    int64_t ms;

    if (clock_gettime(clock_id, &ts) != 0) {
        return 0;
    }
    sec = (int64_t)ts.tv_sec;
    if (sec < 0 || sec > INT64_MAX / 1000) {
        return sec < 0 ? 0 : INT64_MAX;
    }
    ms = (int64_t)(ts.tv_nsec / 1000000L);
    return sec * 1000 + ms;
}

static void put_u16(unsigned char *out, uint16_t value)
{
    out[0] = (unsigned char)value;
    out[1] = (unsigned char)(value >> 8);
}

static void put_u32(unsigned char *out, uint32_t value)
{
    out[0] = (unsigned char)value;
    out[1] = (unsigned char)(value >> 8);
    out[2] = (unsigned char)(value >> 16);
    out[3] = (unsigned char)(value >> 24);
}

static void put_u64(unsigned char *out, uint64_t value)
{
    int i;

    for (i = 0; i < 8; i++) {
        out[i] = (unsigned char)(value >> (8 * i));
    }
}

static int read_u16(const unsigned char *in, uint16_t *out)
{
    *out = (uint16_t)in[0] | (uint16_t)((uint16_t)in[1] << 8);
    return 0;
}

static int read_u32(const unsigned char *in, uint32_t *out)
{
    *out = (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) |
           ((uint32_t)in[3] << 24);
    return 0;
}

static int read_u64(const unsigned char *in, uint64_t *out)
{
    uint64_t value = 0;
    int i;

    for (i = 0; i < 8; i++) {
        value |= (uint64_t)in[i] << (8 * i);
    }
    *out = value;
    return 0;
}

typedef struct mr_snap_rec {
    char *key;
    size_t key_len;
    mr_value value;
    int64_t expire_unix_ms;
} mr_snap_rec;

static void rec_clear(mr_snap_rec *rec)
{
    mr_free(rec->key);
    mr_value_destroy(&rec->value);
    memset(rec, 0, sizeof(*rec));
}

static void recs_free(mr_snap_rec *recs, size_t count)
{
    size_t i;

    for (i = 0; i < count; i++) {
        rec_clear(&recs[i]);
    }
    mr_free(recs);
}

static int entry_expired(const mr_entry *entry, int64_t mono_now)
{
    return entry->expires_at_ms >= 0 && mono_now >= entry->expires_at_ms;
}

static mr_status expire_to_unix(const mr_entry *entry, int64_t mono_now, int64_t wall_now,
                                int64_t *unix_ms)
{
    int64_t remain;

    if (entry->expires_at_ms < 0) {
        *unix_ms = -1;
        return MR_OK;
    }
    remain = entry->expires_at_ms - mono_now;
    if (remain < 0) {
        remain = 0;
    }
    if (wall_now > INT64_MAX - remain) {
        return MR_ERR_LIMIT;
    }
    *unix_ms = wall_now + remain;
    return MR_OK;
}

static mr_status capture(mr_datastore *db, mr_snap_rec **out_recs, size_t *out_count)
{
    int64_t mono_now;
    int64_t wall_now;
    size_t live = 0;
    size_t filled = 0;
    size_t i;
    mr_snap_rec *recs;

    if (pthread_mutex_lock(&db->lock) != 0) {
        return MR_ERR_IO;
    }
    mono_now = clock_ms(CLOCK_MONOTONIC);
    wall_now = clock_ms(CLOCK_REALTIME);
    for (i = 0; i < db->table.bucket_count; i++) {
        mr_entry *cur = db->table.buckets[i];
        while (cur != NULL) {
            if (!entry_expired(cur, mono_now)) {
                if (live == MR_SNAPSHOT_MAX_RECORDS) {
                    pthread_mutex_unlock(&db->lock);
                    return MR_ERR_LIMIT;
                }
                live++;
            }
            cur = cur->bucket_next;
        }
    }

    recs = NULL;
    if (live > 0) {
        recs = mr_calloc(live, sizeof(*recs));
        if (recs == NULL) {
            pthread_mutex_unlock(&db->lock);
            return MR_ERR_NOMEM;
        }
    }

    for (i = 0; i < db->table.bucket_count; i++) {
        mr_entry *cur = db->table.buckets[i];
        while (cur != NULL) {
            mr_snap_rec *rec;
            mr_status status;

            if (entry_expired(cur, mono_now)) {
                cur = cur->bucket_next;
                continue;
            }
            rec = &recs[filled];
            rec->key = mr_malloc(cur->key_length + 1);
            if (rec->key == NULL) {
                pthread_mutex_unlock(&db->lock);
                recs_free(recs, filled);
                return MR_ERR_NOMEM;
            }
            memcpy(rec->key, cur->key, cur->key_length);
            rec->key[cur->key_length] = '\0';
            rec->key_len = cur->key_length;
            status = mr_value_clone(&rec->value, &cur->value);
            if (status != MR_OK) {
                mr_free(rec->key);
                rec->key = NULL;
                pthread_mutex_unlock(&db->lock);
                recs_free(recs, filled);
                return status;
            }
            status = expire_to_unix(cur, mono_now, wall_now, &rec->expire_unix_ms);
            if (status != MR_OK) {
                pthread_mutex_unlock(&db->lock);
                recs_free(recs, filled + 1);
                return status;
            }
            filled++;
            cur = cur->bucket_next;
        }
    }
    pthread_mutex_unlock(&db->lock);
    *out_recs = recs;
    *out_count = filled;
    return MR_OK;
}

struct mr_write_ctx {
    FILE *file;
    uint32_t crc;
    mr_status status;
};

static mr_status emit(struct mr_write_ctx *ctx, const void *data, size_t len)
{
    const unsigned char *bytes = data;
    size_t i;

    if (ctx->status != MR_OK) {
        return ctx->status;
    }
    if (len > 0 && fwrite(data, 1, len, ctx->file) != len) {
        ctx->status = MR_ERR_IO;
        return ctx->status;
    }
    for (i = 0; i < len; i++) {
        ctx->crc = crc_step(ctx->crc, bytes[i]);
    }
    return MR_OK;
}

static mr_status emit_u8(struct mr_write_ctx *ctx, unsigned char value)
{
    return emit(ctx, &value, 1);
}

static mr_status emit_u32(struct mr_write_ctx *ctx, uint32_t value)
{
    unsigned char buf[4];

    put_u32(buf, value);
    return emit(ctx, buf, sizeof buf);
}

static mr_status emit_i64(struct mr_write_ctx *ctx, int64_t value)
{
    unsigned char buf[8];

    put_u64(buf, (uint64_t)value);
    return emit(ctx, buf, sizeof buf);
}

static mr_status emit_bytes(struct mr_write_ctx *ctx, const void *data, size_t len)
{
    mr_status status;

    if (len > UINT32_MAX) {
        return MR_ERR_LIMIT;
    }
    status = emit_u32(ctx, (uint32_t)len);
    if (status != MR_OK) {
        return status;
    }
    return emit(ctx, data, len);
}

static mr_status visit_element(const void *data, size_t len, void *ctx)
{
    return emit_bytes(ctx, data, len);
}

static mr_status write_record(struct mr_write_ctx *ctx, const mr_snap_rec *rec)
{
    unsigned char type;
    mr_status status;

    status = emit_bytes(ctx, rec->key, rec->key_len);
    if (status != MR_OK) {
        return status;
    }
    if (rec->value.type == MR_VALUE_STRING) {
        type = 1;
    } else if (rec->value.type == MR_VALUE_INTEGER) {
        type = 2;
    } else if (rec->value.type == MR_VALUE_LIST) {
        type = 3;
    } else {
        return MR_ERR_CORRUPT;
    }
    status = emit_u8(ctx, type);
    if (status != MR_OK) {
        return status;
    }
    status = emit_i64(ctx, rec->expire_unix_ms);
    if (status != MR_OK) {
        return status;
    }
    if (type == 1) {
        return emit_bytes(ctx, rec->value.as.string.data, rec->value.as.string.length);
    }
    if (type == 2) {
        return emit_i64(ctx, rec->value.as.integer);
    }
    status = emit_u32(ctx, (uint32_t)mr_value_list_count(&rec->value));
    if (status != MR_OK) {
        return status;
    }
    return mr_value_list_foreach(&rec->value, visit_element, ctx);
}

static mr_status write_file(const char *path, const mr_snap_rec *recs, size_t count)
{
    char tmp[MR_SNAP_PATH_MAX + 16];
    unsigned char header[12];
    struct mr_write_ctx ctx;
    int fd;
    int written;
    FILE *file;
    uint32_t final_crc;
    unsigned char crc_buf[4];
    size_t i;

    written = snprintf(tmp, sizeof tmp, "%s.tmp.XXXXXX", path);
    if (written < 0 || (size_t)written >= sizeof tmp) {
        return MR_ERR_LIMIT;
    }
    fd = mkstemp(tmp);
    if (fd < 0) {
        return MR_ERR_IO;
    }
    file = fdopen(fd, "wb");
    if (file == NULL) {
        close(fd);
        unlink(tmp);
        return MR_ERR_IO;
    }

    ctx.file = file;
    ctx.crc = 0xFFFFFFFFu;
    ctx.status = MR_OK;
    memcpy(header, "MRDB", 4);
    put_u16(header + 4, MR_SNAPSHOT_VERSION);
    put_u16(header + 6, 0);
    put_u32(header + 8, (uint32_t)count);
    if (emit(&ctx, header, sizeof header) != MR_OK) {
        fclose(file);
        unlink(tmp);
        return ctx.status;
    }
    for (i = 0; i < count; i++) {
        if (write_record(&ctx, &recs[i]) != MR_OK) {
            fclose(file);
            unlink(tmp);
            return ctx.status != MR_OK ? ctx.status : MR_ERR_IO;
        }
    }
    final_crc = ctx.crc ^ 0xFFFFFFFFu;
    put_u32(crc_buf, final_crc);
    if (fwrite(crc_buf, 1, sizeof crc_buf, file) != sizeof crc_buf || fflush(file) != 0 ||
        fsync(fileno(file)) != 0) {
        fclose(file);
        unlink(tmp);
        return MR_ERR_IO;
    }
    if (fclose(file) != 0) {
        unlink(tmp);
        return MR_ERR_IO;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return MR_ERR_IO;
    }
    return MR_OK;
}

mr_status mr_snapshot_save(mr_datastore *db, const char *path)
{
    mr_snap_rec *recs = NULL;
    size_t count = 0;
    mr_status status;

    if (db == NULL || db->table.buckets == NULL || !db->lock_ready) {
        return MR_ERR_INVALID;
    }
    if (path == NULL) {
        path = mr_snapshot_default_path();
    }
    if (path == NULL || path[0] == '\0' || strlen(path) >= MR_SNAP_PATH_MAX) {
        return MR_ERR_INVALID;
    }

    status = capture(db, &recs, &count);
    if (status != MR_OK) {
        return status;
    }
    status = write_file(path, recs, count);
    recs_free(recs, count);
    return status;
}

struct mr_read_ctx {
    FILE *file;
    uint32_t crc;
};

static mr_status pull(struct mr_read_ctx *ctx, void *buf, size_t len)
{
    unsigned char *bytes = buf;
    size_t i;

    if (len == 0) {
        return MR_OK;
    }
    if (fread(buf, 1, len, ctx->file) != len) {
        return MR_ERR_CORRUPT;
    }
    for (i = 0; i < len; i++) {
        ctx->crc = crc_step(ctx->crc, bytes[i]);
    }
    return MR_OK;
}

static mr_status pull_u8(struct mr_read_ctx *ctx, unsigned char *out)
{
    return pull(ctx, out, 1);
}

static mr_status pull_u32(struct mr_read_ctx *ctx, uint32_t *out)
{
    unsigned char buf[4];
    mr_status status = pull(ctx, buf, sizeof buf);

    if (status != MR_OK) {
        return status;
    }
    read_u32(buf, out);
    return MR_OK;
}

static mr_status pull_i64(struct mr_read_ctx *ctx, int64_t *out)
{
    unsigned char buf[8];
    uint64_t bits = 0;
    mr_status status = pull(ctx, buf, sizeof buf);

    if (status != MR_OK) {
        return status;
    }
    read_u64(buf, &bits);
    *out = (int64_t)bits;
    return MR_OK;
}

static mr_status pull_payload(struct mr_read_ctx *ctx, unsigned char **data, size_t *len)
{
    uint32_t raw = 0;
    mr_status status;

    *data = NULL;
    *len = 0;
    status = pull_u32(ctx, &raw);
    if (status != MR_OK) {
        return status;
    }
    if (raw > MR_STORE_VALUE_MAX) {
        return MR_ERR_CORRUPT;
    }
    if (raw == 0) {
        *data = mr_malloc(1);
        if (*data == NULL) {
            return MR_ERR_NOMEM;
        }
        (*data)[0] = '\0';
        *len = 0;
        return MR_OK;
    }
    *data = mr_malloc((size_t)raw + 1);
    if (*data == NULL) {
        return MR_ERR_NOMEM;
    }
    status = pull(ctx, *data, raw);
    if (status != MR_OK) {
        mr_free(*data);
        *data = NULL;
        return status;
    }
    (*data)[raw] = '\0';
    *len = raw;
    return MR_OK;
}

static mr_status insert_record(mr_datastore *db, const char *key, size_t key_len, mr_value *value,
                               int64_t expire_unix_ms, int64_t mono_now, int64_t wall_now)
{
    mr_entry *entry;
    mr_status status;
    int64_t remain;
    size_t list_len = 0;
    bool exists = false;

    if (expire_unix_ms >= 0 && expire_unix_ms <= wall_now) {
        mr_value_destroy(value);
        return MR_OK;
    }
    status = mr_store_exists(db, key, key_len, &exists);
    if (status != MR_OK) {
        mr_value_destroy(value);
        return status;
    }
    if (exists) {
        mr_value_destroy(value);
        return MR_ERR_CORRUPT;
    }

    if (value->type == MR_VALUE_STRING) {
        status = mr_store_set(db, key, key_len, value->as.string.data, value->as.string.length);
    } else if (value->type == MR_VALUE_INTEGER) {
        int64_t got = 0;
        status = mr_store_add(db, key, key_len, value->as.integer, &got);
    } else if (value->type == MR_VALUE_LIST) {
        status = MR_OK;
        if (mr_value_list_count(value) == 0) {
            mr_bytes junk = {0};
            bool had = false;
            status = mr_store_list_push(db, key, key_len, false, "", 0, &list_len);
            if (status == MR_OK) {
                status = mr_store_list_pop(db, key, key_len, false, &junk, &had);
                mr_bytes_free(&junk);
            }
        }
        while (status == MR_OK && mr_value_list_count(value) > 0) {
            mr_bytes elem = {0};
            status = mr_value_list_pop(value, true, &elem);
            if (status != MR_OK) {
                break;
            }
            status = mr_store_list_push(db, key, key_len, false, elem.data, elem.length, &list_len);
            mr_bytes_free(&elem);
        }
    } else {
        status = MR_ERR_CORRUPT;
    }
    mr_value_destroy(value);
    if (status != MR_OK) {
        return status;
    }
    if (expire_unix_ms < 0) {
        return MR_OK;
    }
    remain = expire_unix_ms - wall_now;
    if (remain < 0) {
        return MR_OK;
    }
    if (mono_now > INT64_MAX - remain) {
        return MR_ERR_LIMIT;
    }
    entry = mr_ht_find(&db->table, key, key_len);
    if (entry == NULL) {
        return MR_ERR_CORRUPT;
    }
    entry->expires_at_ms = mono_now + remain;
    return MR_OK;
}

static mr_status read_one(struct mr_read_ctx *ctx, mr_datastore *db, int64_t mono_now, int64_t wall_now)
{
    unsigned char *key = NULL;
    size_t key_len = 0;
    unsigned char type = 0;
    int64_t expire = 0;
    mr_value value = {0};
    mr_status status;

    status = pull_payload(ctx, &key, &key_len);
    if (status != MR_OK) {
        return status;
    }
    if (key_len == 0 || key_len > MR_STORE_KEY_MAX || memchr(key, '\0', key_len) != NULL) {
        mr_free(key);
        return MR_ERR_CORRUPT;
    }
    status = pull_u8(ctx, &type);
    if (status != MR_OK) {
        mr_free(key);
        return status;
    }
    status = pull_i64(ctx, &expire);
    if (status != MR_OK) {
        mr_free(key);
        return status;
    }

    if (type == 1) {
        unsigned char *data = NULL;
        size_t len = 0;
        status = pull_payload(ctx, &data, &len);
        if (status == MR_OK) {
            status = mr_value_init_string(&value, data, len);
        }
        mr_free(data);
    } else if (type == 2) {
        int64_t number = 0;
        status = pull_i64(ctx, &number);
        if (status == MR_OK) {
            status = mr_value_init_integer(&value, number);
        }
    } else if (type == 3) {
        uint32_t n = 0;
        uint32_t i;
        status = pull_u32(ctx, &n);
        if (status == MR_OK && n > MR_LIST_MAX_COUNT) {
            status = MR_ERR_CORRUPT;
        }
        if (status == MR_OK) {
            status = mr_value_init_list(&value);
        }
        for (i = 0; status == MR_OK && i < n; i++) {
            unsigned char *data = NULL;
            size_t len = 0;
            status = pull_payload(ctx, &data, &len);
            if (status == MR_OK) {
                status = mr_value_list_push(&value, false, data, len);
            }
            mr_free(data);
        }
    } else {
        status = MR_ERR_CORRUPT;
    }

    if (status != MR_OK) {
        mr_value_destroy(&value);
        mr_free(key);
        return status;
    }
    status = insert_record(db, (char *)key, key_len, &value, expire, mono_now, wall_now);
    mr_free(key);
    return status;
}

static mr_status read_file(FILE *file, mr_datastore *db)
{
    struct mr_read_ctx ctx;
    unsigned char header[12];
    uint16_t version = 0;
    uint16_t reserved = 0;
    uint32_t count = 0;
    uint32_t i;
    uint32_t stored = 0;
    unsigned char crc_buf[4];
    unsigned char extra;
    int64_t mono_now;
    int64_t wall_now;
    mr_status status;

    ctx.file = file;
    ctx.crc = 0xFFFFFFFFu;
    status = pull(&ctx, header, sizeof header);
    if (status != MR_OK) {
        return status;
    }
    if (memcmp(header, "MRDB", 4) != 0) {
        return MR_ERR_CORRUPT;
    }
    read_u16(header + 4, &version);
    read_u16(header + 6, &reserved);
    read_u32(header + 8, &count);
    if (version != MR_SNAPSHOT_VERSION || reserved != 0 || count > MR_SNAPSHOT_MAX_RECORDS) {
        return MR_ERR_CORRUPT;
    }

    mono_now = clock_ms(CLOCK_MONOTONIC);
    wall_now = clock_ms(CLOCK_REALTIME);
    for (i = 0; i < count; i++) {
        status = read_one(&ctx, db, mono_now, wall_now);
        if (status != MR_OK) {
            return status;
        }
    }

    if (fread(crc_buf, 1, sizeof crc_buf, file) != sizeof crc_buf) {
        return MR_ERR_CORRUPT;
    }
    read_u32(crc_buf, &stored);
    if (stored != (ctx.crc ^ 0xFFFFFFFFu)) {
        return MR_ERR_CORRUPT;
    }
    if (fread(&extra, 1, 1, file) != 0) {
        return MR_ERR_CORRUPT;
    }
    return MR_OK;
}

static mr_status swap_in(mr_datastore *dst, mr_datastore *src)
{
    mr_hash_table old;

    if (dst->max_memory_bytes != 0 && src->used_bytes > dst->max_memory_bytes) {
        return MR_ERR_LIMIT;
    }
    if (pthread_mutex_lock(&dst->lock) != 0) {
        return MR_ERR_IO;
    }
    old = dst->table;
    dst->table = src->table;
    dst->used_bytes = src->used_bytes;
    memset(&src->table, 0, sizeof src->table);
    pthread_mutex_unlock(&dst->lock);
    mr_ht_destroy(&old);
    mr_store_destroy(src);
    return MR_OK;
}

mr_status mr_snapshot_load(mr_datastore *db, const char *path)
{
    FILE *file;
    mr_datastore temp = {0};
    mr_status status;

    if (db == NULL || db->table.buckets == NULL || !db->lock_ready) {
        return MR_ERR_INVALID;
    }
    if (path == NULL) {
        path = mr_snapshot_default_path();
    }
    if (path == NULL || path[0] == '\0') {
        return MR_ERR_INVALID;
    }

    file = fopen(path, "rb");
    if (file == NULL) {
        return errno == ENOENT ? MR_ERR_NOT_FOUND : MR_ERR_IO;
    }
    status = mr_store_init(&temp, 0);
    if (status != MR_OK) {
        fclose(file);
        return status;
    }
    status = read_file(file, &temp);
    fclose(file);
    if (status != MR_OK) {
        mr_store_destroy(&temp);
        return status;
    }
    status = swap_in(db, &temp);
    if (status != MR_OK) {
        mr_store_destroy(&temp);
    }
    return status;
}
