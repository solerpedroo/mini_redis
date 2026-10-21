#include "commands/executor.h"

#include "common/alloc.h"
#include "persistence/snapshot.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int name_is(const mr_command *cmd, const char *literal)
{
    size_t i;
    size_t n = strlen(literal);

    if (cmd->argc == 0 || cmd->args[0] == NULL || cmd->arg_len[0] != n) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)cmd->args[0][i];
        if (ch >= 'A' && ch <= 'Z') {
            ch = (unsigned char)(ch - (unsigned char)'A' + (unsigned char)'a');
        }
        if (ch != (unsigned char)literal[i]) {
            return 0;
        }
    }
    return 1;
}

static mr_status copy_text(mr_response *out, mr_response_kind kind, const char *text)
{
    size_t len = strlen(text);
    char *owned = mr_malloc(len + 1);

    if (owned == NULL) {
        return MR_ERR_NOMEM;
    }
    memcpy(owned, text, len + 1);
    out->kind = kind;
    out->text = owned;
    out->text_len = len;
    out->integer = 0;
    return MR_OK;
}

static mr_status reply_error(mr_response *out, const char *message)
{
    return copy_text(out, MR_RESP_ERROR, message);
}

static mr_status reply_status(mr_response *out, const char *message)
{
    return copy_text(out, MR_RESP_STATUS, message);
}

static mr_status reply_bulk(mr_response *out, const void *data, size_t len)
{
    char *owned;

    if (len == SIZE_MAX) {
        return MR_ERR_LIMIT;
    }
    owned = mr_malloc(len + 1);
    if (owned == NULL) {
        return MR_ERR_NOMEM;
    }
    if (len > 0 && data != NULL) {
        memcpy(owned, data, len);
    }
    owned[len] = '\0';
    out->kind = MR_RESP_BULK;
    out->text = owned;
    out->text_len = len;
    out->integer = 0;
    return MR_OK;
}

static mr_status reply_integer(mr_response *out, int64_t value)
{
    out->kind = MR_RESP_INTEGER;
    out->text = NULL;
    out->text_len = 0;
    out->integer = value;
    return MR_OK;
}

static mr_status reply_from_store(mr_response *out, mr_status status)
{
    switch (status) {
    case MR_ERR_NOMEM:
        return reply_error(out, "out of memory");
    case MR_ERR_LIMIT:
        return reply_error(out, "limit exceeded");
    case MR_ERR_INVALID:
        return reply_error(out, "invalid key");
    case MR_ERR_TYPE:
        return reply_error(out, "wrong type");
    case MR_ERR_NOT_FOUND:
        return reply_error(out, "not found");
    case MR_ERR_IO:
        return reply_error(out, "io error");
    case MR_ERR_CORRUPT:
        return reply_error(out, "corrupt snapshot");
    default:
        return reply_error(out, "error");
    }
}

static mr_status cmd_ping(const mr_command *cmd, mr_response *out)
{
    if (cmd->argc != 1) {
        return reply_error(out, "wrong number of arguments");
    }
    return reply_status(out, "PONG");
}

static mr_status cmd_set(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    mr_status status;

    if (cmd->argc != 3) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_set(db, cmd->args[1], cmd->arg_len[1], cmd->args[2], cmd->arg_len[2]);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_status(out, "OK");
}

static mr_status cmd_get(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    mr_bytes value = {0};
    mr_status status;

    if (cmd->argc != 2) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_get_copy(db, cmd->args[1], cmd->arg_len[1], &value);
    if (status == MR_ERR_NOT_FOUND) {
        out->kind = MR_RESP_NIL;
        return MR_OK;
    }
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    status = reply_bulk(out, value.data, value.length);
    mr_bytes_free(&value);
    return status;
}

static mr_status cmd_del(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    bool removed = false;
    mr_status status;

    if (cmd->argc != 2) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_del(db, cmd->args[1], cmd->arg_len[1], &removed);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_integer(out, removed ? 1 : 0);
}

static mr_status parse_i64(const char *text, size_t len, int64_t *out)
{
    char buf[32];
    char *end = NULL;
    long long value;

    if (text == NULL || len == 0 || len >= sizeof buf) {
        return MR_ERR_INVALID;
    }
    memcpy(buf, text, len);
    buf[len] = '\0';
    errno = 0;
    value = strtoll(buf, &end, 10);
    if (end == buf || *end != '\0' || errno == ERANGE) {
        return MR_ERR_INVALID;
    }
    *out = (int64_t)value;
    return MR_OK;
}

static mr_status cmd_expire(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    int64_t seconds = 0;
    bool applied = false;
    mr_status status;

    if (cmd->argc != 3) {
        return reply_error(out, "wrong number of arguments");
    }
    if (parse_i64(cmd->args[2], cmd->arg_len[2], &seconds) != MR_OK) {
        return reply_error(out, "invalid integer");
    }
    status = mr_store_expire(db, cmd->args[1], cmd->arg_len[1], seconds, &applied);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_integer(out, applied ? 1 : 0);
}

static mr_status cmd_ttl(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    int64_t seconds = 0;
    mr_status status;

    if (cmd->argc != 2) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_ttl(db, cmd->args[1], cmd->arg_len[1], &seconds);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_integer(out, seconds);
}

static mr_status cmd_persist(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    bool cleared = false;
    mr_status status;

    if (cmd->argc != 2) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_persist(db, cmd->args[1], cmd->arg_len[1], &cleared);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_integer(out, cleared ? 1 : 0);
}

static mr_status cmd_exists(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    bool present = false;
    mr_status status;

    if (cmd->argc != 2) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_exists(db, cmd->args[1], cmd->arg_len[1], &present);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_integer(out, present ? 1 : 0);
}

static mr_status cmd_incr(mr_datastore *db, const mr_command *cmd, mr_response *out, int64_t delta)
{
    int64_t value = 0;
    mr_status status;

    if (cmd->argc != 2) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_add(db, cmd->args[1], cmd->arg_len[1], delta, &value);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_integer(out, value);
}

static mr_status cmd_lpush(mr_datastore *db, const mr_command *cmd, mr_response *out, bool to_left)
{
    size_t length = 0;
    mr_status status;

    if (cmd->argc != 3) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_list_push(db, cmd->args[1], cmd->arg_len[1], to_left,
                                cmd->args[2], cmd->arg_len[2], &length);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_integer(out, (int64_t)length);
}

static mr_status cmd_lpop(mr_datastore *db, const mr_command *cmd, mr_response *out, bool from_left)
{
    mr_bytes value = {0};
    bool had = false;
    mr_status status;

    if (cmd->argc != 2) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_list_pop(db, cmd->args[1], cmd->arg_len[1], from_left, &value, &had);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    if (!had) {
        out->kind = MR_RESP_NIL;
        return MR_OK;
    }
    status = reply_bulk(out, value.data, value.length);
    mr_bytes_free(&value);
    return status;
}

static void free_items(mr_bytes *items, size_t count)
{
    size_t i;

    for (i = 0; i < count; i++) {
        mr_bytes_free(&items[i]);
    }
    mr_free(items);
}

static mr_status cmd_lrange(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    int64_t start = 0;
    int64_t stop = 0;
    mr_bytes *items = NULL;
    size_t count = 0;
    mr_status status;

    if (cmd->argc != 4) {
        return reply_error(out, "wrong number of arguments");
    }
    if (parse_i64(cmd->args[2], cmd->arg_len[2], &start) != MR_OK ||
        parse_i64(cmd->args[3], cmd->arg_len[3], &stop) != MR_OK) {
        return reply_error(out, "invalid integer");
    }
    status = mr_store_list_range(db, cmd->args[1], cmd->arg_len[1], start, stop, &items, &count);
    if (status != MR_OK) {
        free_items(items, count);
        return reply_from_store(out, status);
    }
    out->kind = MR_RESP_ARRAY;
    out->items = items;
    out->item_count = count;
    return MR_OK;
}

void mr_response_destroy(mr_response *response)
{
    if (response == NULL) {
        return;
    }
    mr_free(response->text);
    free_items(response->items, response->item_count);
    memset(response, 0, sizeof(*response));
}

static mr_status cmd_save(mr_datastore *db, const mr_command *cmd, mr_response *out);
static mr_status cmd_info(mr_datastore *db, const mr_command *cmd, mr_response *out);
static mr_status cmd_dbsize(mr_datastore *db, const mr_command *cmd, mr_response *out);
static mr_status cmd_keys(mr_datastore *db, const mr_command *cmd, mr_response *out);
static mr_status cmd_flushall(mr_datastore *db, const mr_command *cmd, mr_response *out);

static mr_status finish_command(mr_datastore *db, mr_status status)
{
    mr_status counted;

    if (status != MR_OK) {
        return status;
    }
    counted = mr_store_count_command(db);
    return counted == MR_OK ? status : counted;
}

mr_status mr_execute_command(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    mr_status status;

    if (db == NULL || cmd == NULL || out == NULL || cmd->argc == 0) {
        return MR_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));

    if (name_is(cmd, "ping")) {
        status = cmd_ping(cmd, out);
    } else if (name_is(cmd, "set")) {
        status = cmd_set(db, cmd, out);
    } else if (name_is(cmd, "get")) {
        status = cmd_get(db, cmd, out);
    } else if (name_is(cmd, "del")) {
        status = cmd_del(db, cmd, out);
    } else if (name_is(cmd, "exists")) {
        status = cmd_exists(db, cmd, out);
    } else if (name_is(cmd, "expire")) {
        status = cmd_expire(db, cmd, out);
    } else if (name_is(cmd, "ttl")) {
        status = cmd_ttl(db, cmd, out);
    } else if (name_is(cmd, "persist")) {
        status = cmd_persist(db, cmd, out);
    } else if (name_is(cmd, "incr")) {
        status = cmd_incr(db, cmd, out, 1);
    } else if (name_is(cmd, "decr")) {
        status = cmd_incr(db, cmd, out, -1);
    } else if (name_is(cmd, "lpush")) {
        status = cmd_lpush(db, cmd, out, true);
    } else if (name_is(cmd, "rpush")) {
        status = cmd_lpush(db, cmd, out, false);
    } else if (name_is(cmd, "lpop")) {
        status = cmd_lpop(db, cmd, out, true);
    } else if (name_is(cmd, "rpop")) {
        status = cmd_lpop(db, cmd, out, false);
    } else if (name_is(cmd, "lrange")) {
        status = cmd_lrange(db, cmd, out);
    } else if (name_is(cmd, "save")) {
        status = cmd_save(db, cmd, out);
    } else if (name_is(cmd, "info") || name_is(cmd, "stats")) {
        status = cmd_info(db, cmd, out);
    } else if (name_is(cmd, "dbsize")) {
        status = cmd_dbsize(db, cmd, out);
    } else if (name_is(cmd, "keys")) {
        status = cmd_keys(db, cmd, out);
    } else if (name_is(cmd, "flushall")) {
        status = cmd_flushall(db, cmd, out);
    } else {
        status = reply_error(out, "unknown command");
    }
    return finish_command(db, status);
}

static mr_status cmd_save(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    char path[512];
    const char *use;
    mr_status status;

    if (cmd->argc == 1) {
        use = mr_snapshot_default_path();
        if (use == NULL) {
            return reply_error(out, "no snapshot path");
        }
    } else if (cmd->argc == 2) {
        if (cmd->args[1] == NULL || cmd->arg_len[1] == 0 || cmd->arg_len[1] >= sizeof path) {
            return reply_error(out, "invalid path");
        }
        memcpy(path, cmd->args[1], cmd->arg_len[1]);
        path[cmd->arg_len[1]] = '\0';
        use = path;
    } else {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_snapshot_save(db, use);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_status(out, "OK");
}

static mr_status cmd_info(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    mr_store_stats stats;
    char text[768];
    const char *policy;
    int wrote;
    mr_status status;

    if (cmd->argc != 1) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_get_stats(db, &stats);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    if (stats.policy == MR_EVICT_ALLKEYS_LRU) {
        policy = "allkeys-lru";
    } else if (stats.policy == MR_EVICT_NOEVICTION) {
        policy = "noeviction";
    } else {
        policy = "unknown";
    }
    wrote = snprintf(text, sizeof text,
                     "keys=%zu\n"
                     "used_bytes=%zu\n"
                     "max_memory_bytes=%zu\n"
                     "estimate_bytes=%zu\n"
                     "expired_keys=%llu\n"
                     "evicted_keys=%llu\n"
                     "policy=%s\n"
                     "commands=%llu\n"
                     "hits=%llu\n"
                     "misses=%llu\n",
                     stats.keys, stats.used_bytes, stats.max_memory_bytes, stats.estimate_bytes,
                     (unsigned long long)stats.expired_keys, (unsigned long long)stats.evicted_keys,
                     policy, (unsigned long long)stats.commands, (unsigned long long)stats.hits,
                     (unsigned long long)stats.misses);
    if (wrote < 0 || (size_t)wrote >= sizeof text) {
        return reply_error(out, "limit exceeded");
    }
    return reply_bulk(out, text, (size_t)wrote);
}

static mr_status cmd_dbsize(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    size_t count = 0;
    mr_status status;

    if (cmd->argc != 1) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_dbsize(db, &count);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    if (count > (size_t)INT64_MAX) {
        return reply_error(out, "limit exceeded");
    }
    return reply_integer(out, (int64_t)count);
}

static mr_status cmd_keys(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    mr_bytes *items = NULL;
    size_t count = 0;
    mr_status status;

    if (cmd->argc != 2) {
        return reply_error(out, "wrong number of arguments");
    }
    if (cmd->arg_len[1] != 1 || cmd->args[1][0] != '*') {
        return reply_error(out, "pattern must be *");
    }
    status = mr_store_keys(db, &items, &count);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    out->kind = MR_RESP_ARRAY;
    out->items = items;
    out->item_count = count;
    return MR_OK;
}

static mr_status cmd_flushall(mr_datastore *db, const mr_command *cmd, mr_response *out)
{
    mr_status status;

    if (cmd->argc != 1) {
        return reply_error(out, "wrong number of arguments");
    }
    status = mr_store_flush(db);
    if (status != MR_OK) {
        return reply_from_store(out, status);
    }
    return reply_status(out, "OK");
}

static mr_status enc_reserve(unsigned char **buf, size_t *len, size_t *cap, size_t extra)
{
    size_t need;
    size_t next;
    unsigned char *grown;

    if (extra > MR_RESPONSE_MAX_BYTES || *len > MR_RESPONSE_MAX_BYTES - extra) {
        return MR_ERR_LIMIT;
    }
    need = *len + extra;
    if (need <= *cap) {
        return MR_OK;
    }

    next = (*cap == 0) ? 64 : *cap;
    while (next < need) {
        if (next > MR_RESPONSE_MAX_BYTES / 2) {
            next = need;
            break;
        }
        next *= 2;
    }
    if (next > MR_RESPONSE_MAX_BYTES) {
        return MR_ERR_LIMIT;
    }
    grown = mr_realloc(*buf, next);
    if (grown == NULL) {
        return MR_ERR_NOMEM;
    }
    *buf = grown;
    *cap = next;
    return MR_OK;
}

static mr_status enc_append(unsigned char **buf, size_t *len, size_t *cap,
                            const void *data, size_t n)
{
    mr_status status = enc_reserve(buf, len, cap, n);
    if (status != MR_OK) {
        return status;
    }
    if (n > 0) {
        memcpy(*buf + *len, data, n);
        *len += n;
    }
    return MR_OK;
}

static mr_status enc_cstr(unsigned char **buf, size_t *len, size_t *cap, const char *text)
{
    return enc_append(buf, len, cap, text, strlen(text));
}

mr_status mr_response_encode(const mr_response *response, mr_bytes *out)
{
    unsigned char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    mr_status status = MR_OK;
    char header[64];
    int written;

    if (response == NULL || out == NULL) {
        return MR_ERR_INVALID;
    }
    out->data = NULL;
    out->length = 0;

    switch (response->kind) {
    case MR_RESP_STATUS:
        if (response->text == NULL) {
            return MR_ERR_INVALID;
        }
        status = enc_cstr(&buf, &len, &cap, "+");
        if (status == MR_OK) {
            status = enc_append(&buf, &len, &cap, response->text, response->text_len);
        }
        if (status == MR_OK) {
            status = enc_cstr(&buf, &len, &cap, "\r\n");
        }
        break;
    case MR_RESP_ERROR:
        if (response->text == NULL) {
            return MR_ERR_INVALID;
        }
        status = enc_cstr(&buf, &len, &cap, "-ERR ");
        if (status == MR_OK) {
            status = enc_append(&buf, &len, &cap, response->text, response->text_len);
        }
        if (status == MR_OK) {
            status = enc_cstr(&buf, &len, &cap, "\r\n");
        }
        break;
    case MR_RESP_INTEGER:
        written = snprintf(header, sizeof header, ":%lld\r\n", (long long)response->integer);
        if (written < 0 || (size_t)written >= sizeof header) {
            return MR_ERR_INVALID;
        }
        status = enc_append(&buf, &len, &cap, header, (size_t)written);
        break;
    case MR_RESP_NIL:
        status = enc_cstr(&buf, &len, &cap, "$-1\r\n");
        break;
    case MR_RESP_ARRAY:
        written = snprintf(header, sizeof header, "*%zu\r\n", response->item_count);
        if (written < 0 || (size_t)written >= sizeof header) {
            return MR_ERR_INVALID;
        }
        status = enc_append(&buf, &len, &cap, header, (size_t)written);
        if (status == MR_OK && response->item_count > 0 && response->items == NULL) {
            mr_free(buf);
            return MR_ERR_INVALID;
        }
        for (size_t item = 0; status == MR_OK && item < response->item_count; item++) {
            written = snprintf(header, sizeof header, "$%zu\r\n", response->items[item].length);
            if (written < 0 || (size_t)written >= sizeof header) {
                status = MR_ERR_INVALID;
                break;
            }
            status = enc_append(&buf, &len, &cap, header, (size_t)written);
            if (status == MR_OK && response->items[item].length > 0) {
                if (response->items[item].data == NULL) {
                    status = MR_ERR_INVALID;
                } else {
                    status = enc_append(&buf, &len, &cap, response->items[item].data,
                                        response->items[item].length);
                }
            }
            if (status == MR_OK) {
                status = enc_cstr(&buf, &len, &cap, "\r\n");
            }
        }
        break;
    case MR_RESP_BULK:
        written = snprintf(header, sizeof header, "$%zu\r\n", response->text_len);
        if (written < 0 || (size_t)written >= sizeof header) {
            return MR_ERR_INVALID;
        }
        status = enc_append(&buf, &len, &cap, header, (size_t)written);
        if (status == MR_OK && response->text_len > 0) {
            if (response->text == NULL) {
                mr_free(buf);
                return MR_ERR_INVALID;
            }
            status = enc_append(&buf, &len, &cap, response->text, response->text_len);
        }
        if (status == MR_OK) {
            status = enc_cstr(&buf, &len, &cap, "\r\n");
        }
        break;
    case MR_RESP_NONE:
    default:
        mr_free(buf);
        return MR_ERR_INVALID;
    }

    if (status != MR_OK) {
        mr_free(buf);
        return status;
    }

    out->data = buf;
    out->length = len;
    return MR_OK;
}
