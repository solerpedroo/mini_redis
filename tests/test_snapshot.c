#include "commands/executor.h"
#include "commands/parser.h"
#include "common/alloc.h"
#include "core/datastore.h"
#include "core/hashtable.h"
#include "persistence/snapshot.h"
#include "test_util.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char g_path[64];

static void make_path(void)
{
    snprintf(g_path, sizeof g_path, "/tmp/mrdb-%d.mrdb", (int)getpid());
    unlink(g_path);
}

static void free_items(mr_bytes *items, size_t count)
{
    size_t i;

    for (i = 0; i < count; i++) {
        mr_bytes_free(&items[i]);
    }
    free(items);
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

static int write_all(const char *path, const unsigned char *data, size_t len)
{
    FILE *file = fopen(path, "wb");
    size_t wrote;

    if (file == NULL) {
        return -1;
    }
    wrote = fwrite(data, 1, len, file);
    if (fclose(file) != 0 || wrote != len) {
        return -1;
    }
    return 0;
}

/* Arquivo válido com uma chave já vencida em 1970. O load deve ignorá-la. */
static int write_expired_fixture(const char *path)
{
    unsigned char body[40];
    unsigned char file[44];
    uint32_t crc;
    size_t n = 0;

    memcpy(body + n, "MRDB", 4);
    n += 4;
    put_u16(body + n, 1);
    n += 2;
    put_u16(body + n, 0);
    n += 2;
    put_u32(body + n, 1);
    n += 4;
    put_u32(body + n, 3);
    n += 4;
    memcpy(body + n, "old", 3);
    n += 3;
    body[n++] = 1;
    memset(body + n, 0, 8);
    n += 8;
    put_u32(body + n, 1);
    n += 4;
    body[n++] = 'x';

    crc = mr_snapshot_crc32(body, n);
    memcpy(file, body, n);
    put_u32(file + n, crc);
    return write_all(path, file, n + 4);
}

static void test_crc(void)
{
    EXPECT(mr_snapshot_crc32("123456789", 9) == 0xCBF43926u);
    EXPECT(mr_snapshot_crc32("", 0) == 0u);
}

static void test_roundtrip(void)
{
    mr_datastore src = {0};
    mr_datastore dst = {0};
    mr_bytes got = {0};
    mr_bytes *items = NULL;
    size_t count = 0;
    size_t list_len = 0;
    int64_t number = 0;
    int64_t ttl = 0;
    bool applied = false;
    bool exists = false;
    bool had = false;
    char key[8];
    char value[8];
    int i;

    EXPECT(mr_store_init(&src, 0) == MR_OK);
    for (i = 0; i < 1000; i++) {
        snprintf(key, sizeof key, "k%04d", i);
        snprintf(value, sizeof value, "v%04d", i);
        EXPECT(mr_store_set(&src, key, 5, value, 5) == MR_OK);
    }
    EXPECT(mr_store_add(&src, "min", 3, INT64_MIN, &number) == MR_OK);
    EXPECT(number == INT64_MIN);
    EXPECT(mr_store_list_push(&src, "fila", 4, true, "b", 1, &list_len) == MR_OK);
    EXPECT(mr_store_list_push(&src, "fila", 4, true, "a", 1, &list_len) == MR_OK);
    EXPECT(mr_store_list_push(&src, "fila", 4, false, "c", 1, &list_len) == MR_OK);
    EXPECT(mr_store_list_push(&src, "vazia", 5, false, "", 0, &list_len) == MR_OK);
    EXPECT(mr_store_list_pop(&src, "vazia", 5, true, &got, &had) == MR_OK);
    EXPECT(had == true);
    mr_bytes_free(&got);
    EXPECT(mr_store_set(&src, "viva", 4, "sim", 3) == MR_OK);
    EXPECT(mr_store_expire(&src, "viva", 4, 3600, &applied) == MR_OK);
    EXPECT(applied == true);

    EXPECT(mr_snapshot_save(&src, g_path) == MR_OK);
    mr_store_destroy(&src);

    EXPECT(mr_store_init(&dst, 0) == MR_OK);
    EXPECT(mr_store_set(&dst, "keep", 4, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&dst, g_path) == MR_OK);
    EXPECT(mr_store_exists(&dst, "keep", 4, &exists) == MR_OK);
    EXPECT(exists == false);

    for (i = 0; i < 1000; i++) {
        snprintf(key, sizeof key, "k%04d", i);
        snprintf(value, sizeof value, "v%04d", i);
        EXPECT(mr_store_get_copy(&dst, key, 5, &got) == MR_OK);
        EXPECT(got.length == 5 && memcmp(got.data, value, 5) == 0);
        mr_bytes_free(&got);
    }
    EXPECT(mr_store_add(&dst, "min", 3, 0, &number) == MR_OK);
    EXPECT(number == INT64_MIN);
    EXPECT(mr_store_list_range(&dst, "fila", 4, 0, -1, &items, &count) == MR_OK);
    EXPECT(count == 3);
    EXPECT(items != NULL && items[0].data[0] == 'a' && items[1].data[0] == 'b' &&
           items[2].data[0] == 'c');
    free_items(items, count);
    EXPECT(mr_store_exists(&dst, "vazia", 5, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_list_range(&dst, "vazia", 5, 0, -1, &items, &count) == MR_OK);
    EXPECT(count == 0 && items == NULL);
    EXPECT(mr_store_ttl(&dst, "viva", 4, &ttl) == MR_OK);
    EXPECT(ttl >= 3590 && ttl <= 3600);
    mr_store_destroy(&dst);
}

static void test_expired_and_corrupt(void)
{
    mr_datastore db = {0};
    mr_entry *entry;
    mr_bytes got = {0};
    bool exists = false;
    unsigned char byte;
    FILE *file;
    long size;

    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "velha", 5, "x", 1) == MR_OK);
    EXPECT(pthread_mutex_lock(&db.lock) == 0);
    entry = mr_ht_find(&db.table, "velha", 5);
    EXPECT(entry != NULL);
    if (entry != NULL) {
        entry->expires_at_ms = 0;
    }
    EXPECT(pthread_mutex_unlock(&db.lock) == 0);
    EXPECT(mr_snapshot_save(&db, g_path) == MR_OK);
    mr_store_destroy(&db);

    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "keep", 4, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&db, g_path) == MR_OK);
    EXPECT(mr_store_exists(&db, "velha", 5, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_exists(&db, "keep", 4, &exists) == MR_OK);
    EXPECT(exists == false);
    mr_store_destroy(&db);

    EXPECT(write_expired_fixture(g_path) == 0);
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "keep", 4, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&db, g_path) == MR_OK);
    EXPECT(mr_store_exists(&db, "old", 3, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_get_copy(&db, "keep", 4, &got) == MR_ERR_NOT_FOUND);
    mr_store_destroy(&db);

    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "ok", 2, "abc", 3) == MR_OK);
    EXPECT(mr_snapshot_save(&db, g_path) == MR_OK);
    mr_store_destroy(&db);

    file = fopen(g_path, "r+b");
    EXPECT(file != NULL);
    if (file != NULL) {
        EXPECT(fseek(file, 0, SEEK_END) == 0);
        size = ftell(file);
        EXPECT(size > 4);
        EXPECT(fseek(file, size - 1, SEEK_SET) == 0);
        EXPECT(fread(&byte, 1, 1, file) == 1);
        EXPECT(fseek(file, size - 1, SEEK_SET) == 0);
        byte = (unsigned char)(byte ^ 0xFFu);
        EXPECT(fwrite(&byte, 1, 1, file) == 1);
        fclose(file);
    }

    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "keep", 4, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&db, g_path) == MR_ERR_CORRUPT);
    EXPECT(mr_store_get_copy(&db, "keep", 4, &got) == MR_OK);
    EXPECT(got.length == 1 && got.data[0] == '1');
    mr_bytes_free(&got);
    mr_store_destroy(&db);

    EXPECT(write_all(g_path, (const unsigned char *)"MRDB", 4) == 0);
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "keep", 4, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&db, g_path) == MR_ERR_CORRUPT);
    EXPECT(mr_store_exists(&db, "keep", 4, &exists) == MR_OK);
    EXPECT(exists == true);
    mr_store_destroy(&db);
}

static void test_rejects(const char *good)
{
    mr_datastore db = {0};
    mr_bytes got = {0};
    unsigned char *copy = NULL;
    FILE *file;
    long size;
    size_t n;

    file = fopen(good, "rb");
    EXPECT(file != NULL);
    if (file == NULL) {
        return;
    }
    EXPECT(fseek(file, 0, SEEK_END) == 0);
    size = ftell(file);
    EXPECT(size > 12);
    EXPECT(fseek(file, 0, SEEK_SET) == 0);
    copy = malloc((size_t)size + 1);
    EXPECT(copy != NULL);
    if (copy == NULL) {
        fclose(file);
        return;
    }
    n = fread(copy, 1, (size_t)size, file);
    fclose(file);
    EXPECT(n == (size_t)size);

    copy[4] = 2;
    EXPECT(write_all(g_path, copy, n) == 0);
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "keep", 4, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&db, g_path) == MR_ERR_CORRUPT);
    EXPECT(mr_store_get_copy(&db, "keep", 4, &got) == MR_OK);
    mr_bytes_free(&got);
    mr_store_destroy(&db);

    copy[4] = 1;
    copy[n] = 0xAB;
    EXPECT(write_all(g_path, copy, n + 1) == 0);
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "keep", 4, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&db, g_path) == MR_ERR_CORRUPT);
    EXPECT(mr_store_get_copy(&db, "keep", 4, &got) == MR_OK);
    EXPECT(got.length == 1);
    mr_bytes_free(&got);
    mr_store_destroy(&db);
    free(copy);
}

static void test_limit_and_oom(void)
{
    mr_datastore src = {0};
    mr_datastore dst = {0};
    mr_bytes got = {0};

    EXPECT(mr_store_init(&src, 0) == MR_OK);
    EXPECT(mr_store_set(&src, "abcd", 4, "12345", 5) == MR_OK);
    EXPECT(mr_snapshot_save(&src, g_path) == MR_OK);
    mr_store_destroy(&src);

    EXPECT(mr_store_init(&dst, 4) == MR_OK);
    EXPECT(mr_store_set(&dst, "z", 1, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&dst, g_path) == MR_ERR_LIMIT);
    EXPECT(mr_store_get_copy(&dst, "z", 1, &got) == MR_OK);
    EXPECT(got.length == 1 && got.data[0] == '1');
    mr_bytes_free(&got);
    mr_store_destroy(&dst);

    unlink(g_path);
    EXPECT(mr_store_init(&src, 0) == MR_OK);
    EXPECT(mr_store_set(&src, "a", 1, "b", 1) == MR_OK);
    mr_alloc_fail_next();
    EXPECT(mr_snapshot_save(&src, g_path) == MR_ERR_NOMEM);
    mr_alloc_reset_fail();
    EXPECT(mr_store_init(&dst, 0) == MR_OK);
    EXPECT(mr_snapshot_load(&dst, g_path) == MR_ERR_NOT_FOUND);
    mr_store_destroy(&dst);
    mr_store_destroy(&src);
}

static void test_save_command(void)
{
    mr_datastore db = {0};
    mr_datastore loaded = {0};
    mr_command cmd = {0};
    mr_response response = {0};
    mr_bytes wire = {0};
    mr_bytes got = {0};
    const char *line = "SAVE";

    EXPECT(mr_snapshot_default_path() == NULL);
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_parse_command(line, 4, &cmd) == MR_OK);
    EXPECT(mr_execute_command(&db, &cmd, &response) == MR_OK);
    EXPECT(mr_response_encode(&response, &wire) == MR_OK);
    EXPECT(wire.length == 23 && memcmp(wire.data, "-ERR no snapshot path\r\n", 23) == 0);
    mr_bytes_free(&wire);
    mr_response_destroy(&response);
    mr_command_destroy(&cmd);

    EXPECT(mr_snapshot_set_default_path(g_path) == MR_OK);
    EXPECT(mr_store_set(&db, "nome", 4, "Ana", 3) == MR_OK);
    EXPECT(mr_parse_command(line, 4, &cmd) == MR_OK);
    EXPECT(mr_execute_command(&db, &cmd, &response) == MR_OK);
    EXPECT(response.kind == MR_RESP_STATUS);
    mr_response_destroy(&response);
    mr_command_destroy(&cmd);
    mr_store_destroy(&db);

    EXPECT(mr_store_init(&loaded, 0) == MR_OK);
    EXPECT(mr_snapshot_load(&loaded, NULL) == MR_OK);
    EXPECT(mr_store_get_copy(&loaded, "nome", 4, &got) == MR_OK);
    EXPECT(got.length == 3 && memcmp(got.data, "Ana", 3) == 0);
    mr_bytes_free(&got);
    mr_store_destroy(&loaded);
    mr_snapshot_set_default_path(NULL);
}

static void test_empty_replaces(void)
{
    mr_datastore src = {0};
    mr_datastore dst = {0};
    bool exists = false;

    EXPECT(mr_store_init(&src, 0) == MR_OK);
    EXPECT(mr_snapshot_save(&src, g_path) == MR_OK);
    mr_store_destroy(&src);
    EXPECT(mr_store_init(&dst, 0) == MR_OK);
    EXPECT(mr_store_set(&dst, "keep", 4, "1", 1) == MR_OK);
    EXPECT(mr_snapshot_load(&dst, g_path) == MR_OK);
    EXPECT(mr_store_exists(&dst, "keep", 4, &exists) == MR_OK);
    EXPECT(exists == false);
    mr_store_destroy(&dst);
}

int test_snapshot(void)
{
    char good[64];

    mr_snapshot_set_default_path(NULL);
    make_path();
    test_crc();
    test_roundtrip();

    snprintf(good, sizeof good, "/tmp/mrdb-%d-good.mrdb", (int)getpid());
    unlink(good);
    {
        mr_datastore src = {0};
        EXPECT(mr_store_init(&src, 0) == MR_OK);
        EXPECT(mr_store_set(&src, "ok", 2, "abc", 3) == MR_OK);
        EXPECT(mr_snapshot_save(&src, good) == MR_OK);
        mr_store_destroy(&src);
    }

    test_expired_and_corrupt();
    test_rejects(good);
    test_limit_and_oom();
    test_empty_replaces();
    test_save_command();
    unlink(g_path);
    unlink(good);
    mr_snapshot_set_default_path(NULL);
    return mr_test_report("snapshot");
}
