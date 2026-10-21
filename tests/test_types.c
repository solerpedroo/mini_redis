#include "commands/executor.h"
#include "commands/parser.h"
#include "common/alloc.h"
#include "core/datastore.h"
#include "core/value.h"
#include "test_util.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int64_t g_now = 0;

static int64_t fake_now(void)
{
    return g_now;
}

static void expect_wire(mr_datastore *db, const char *line, const char *expected)
{
    mr_command cmd = {0};
    mr_response response = {0};
    mr_bytes wire = {0};
    size_t n = strlen(expected);

    if (mr_parse_command(line, strlen(line), &cmd) != MR_OK ||
        mr_execute_command(db, &cmd, &response) != MR_OK ||
        mr_response_encode(&response, &wire) != MR_OK ||
        wire.length != n || wire.data == NULL || memcmp(wire.data, expected, n) != 0) {
        EXPECT(0);
    }
    mr_command_destroy(&cmd);
    mr_response_destroy(&response);
    mr_bytes_free(&wire);
}

static void free_items(mr_bytes *items, size_t count)
{
    size_t i;

    for (i = 0; i < count; i++) {
        mr_bytes_free(&items[i]);
    }
    mr_free(items);
}

static void test_integer(void)
{
    mr_datastore db = {0};
    mr_value original = {0};
    mr_value clone = {0};
    int64_t value = 0;
    int64_t ttl = 0;
    bool applied = false;
    mr_bytes got = {0};

    EXPECT(mr_value_init_integer(&original, INT64_MAX) == MR_OK);
    EXPECT(mr_value_clone(&clone, &original) == MR_OK);
    EXPECT(clone.as.integer == INT64_MAX);
    EXPECT(clone.type == MR_VALUE_INTEGER);
    mr_value_destroy(&original);
    mr_value_destroy(&clone);

    g_now = 1000;
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_add(&db, "n", 1, 1, &value) == MR_OK);
    EXPECT(value == 1);
    EXPECT(mr_store_add(&db, "n", 1, 1, &value) == MR_OK);
    EXPECT(value == 2);
    EXPECT(mr_store_add(&db, "n", 1, -1, &value) == MR_OK);
    EXPECT(value == 1);

    EXPECT(mr_store_add(&db, "top", 3, INT64_MAX, &value) == MR_OK);
    EXPECT(mr_store_add(&db, "top", 3, 1, &value) == MR_ERR_LIMIT);
    EXPECT(mr_store_add(&db, "top", 3, 0, &value) == MR_OK);
    EXPECT(value == INT64_MAX);

    EXPECT(mr_store_add(&db, "bot", 3, INT64_MIN, &value) == MR_OK);
    EXPECT(mr_store_add(&db, "bot", 3, -1, &value) == MR_ERR_LIMIT);
    EXPECT(mr_store_add(&db, "bot", 3, 0, &value) == MR_OK);
    EXPECT(value == INT64_MIN);

    EXPECT(mr_store_set(&db, "s", 1, "abc", 3) == MR_OK);
    EXPECT(mr_store_add(&db, "s", 1, 1, &value) == MR_ERR_TYPE);
    EXPECT(mr_store_get_copy(&db, "s", 1, &got) == MR_OK);
    EXPECT(got.length == 3 && memcmp(got.data, "abc", 3) == 0);
    mr_bytes_free(&got);

    EXPECT(mr_store_add(&db, "n", 1, 0, &value) == MR_OK);
    EXPECT(mr_store_expire(&db, "n", 1, 30, &applied) == MR_OK);
    EXPECT(mr_store_add(&db, "n", 1, 1, &value) == MR_OK);
    EXPECT(value == 2);
    EXPECT(mr_store_ttl(&db, "n", 1, &ttl) == MR_OK);
    EXPECT(ttl == 30);
    EXPECT(mr_store_set(&db, "n", 1, "x", 1) == MR_OK);
    EXPECT(mr_store_ttl(&db, "n", 1, &ttl) == MR_OK);
    EXPECT(ttl == -1);
    EXPECT(mr_store_get_copy(&db, "n", 1, &got) == MR_OK);
    mr_bytes_free(&got);

    expect_wire(&db, "INCR visitas", ":1\r\n");
    expect_wire(&db, "INCR visitas", ":2\r\n");
    expect_wire(&db, "DECR visitas", ":1\r\n");
    expect_wire(&db, "GET visitas", "-ERR wrong type\r\n");
    expect_wire(&db, "INCR s", "-ERR wrong type\r\n");
    expect_wire(&db, "INCR top", "-ERR limit exceeded\r\n");
    expect_wire(&db, "DECR bot", "-ERR limit exceeded\r\n");

    mr_store_destroy(&db);
}

static void test_list(void)
{
    mr_datastore db = {0};
    mr_value original = {0};
    mr_value clone = {0};
    mr_bytes got = {0};
    mr_bytes *items = NULL;
    size_t count = 0;
    size_t length = 0;
    bool had = true;
    bool exists = false;
    int64_t ttl = 0;
    bool applied = false;
    mr_store_stats stats = {0};

    EXPECT(mr_value_init_list(&original) == MR_OK);
    EXPECT(mr_value_list_push(&original, true, "a", 1) == MR_OK);
    EXPECT(mr_value_list_push(&original, false, "b", 1) == MR_OK);
    EXPECT(mr_value_clone(&clone, &original) == MR_OK);
    EXPECT(mr_value_list_pop(&original, true, &got) == MR_OK);
    EXPECT(got.length == 1 && got.data[0] == 'a');
    mr_bytes_free(&got);
    EXPECT(mr_value_list_count(&clone) == 2);
    EXPECT(mr_value_list_range(&clone, 0, -1, &items, &count) == MR_OK);
    EXPECT(count == 2);
    EXPECT(items[0].data[0] == 'a' && items[1].data[0] == 'b');
    free_items(items, count);
    mr_value_destroy(&original);
    mr_value_destroy(&clone);

    g_now = 5000;
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_list_pop(&db, "vazia", 5, true, &got, &had) == MR_OK);
    EXPECT(had == false);

    EXPECT(mr_store_list_push(&db, "fila", 4, true, "a", 1, &length) == MR_OK);
    EXPECT(length == 1);
    EXPECT(mr_store_list_push(&db, "fila", 4, true, "b", 1, &length) == MR_OK);
    EXPECT(length == 2);
    EXPECT(mr_store_list_push(&db, "fila", 4, false, "c", 1, &length) == MR_OK);
    EXPECT(length == 3);
    EXPECT(mr_store_list_range(&db, "fila", 4, 0, -1, &items, &count) == MR_OK);
    EXPECT(count == 3);
    EXPECT(items[0].data[0] == 'b' && items[1].data[0] == 'a' && items[2].data[0] == 'c');
    free_items(items, count);

    EXPECT(mr_store_list_range(&db, "fila", 4, -1, -1, &items, &count) == MR_OK);
    EXPECT(count == 1 && items[0].data[0] == 'c');
    free_items(items, count);
    EXPECT(mr_store_list_range(&db, "fila", 4, -100, 100, &items, &count) == MR_OK);
    EXPECT(count == 3);
    free_items(items, count);
    EXPECT(mr_store_list_range(&db, "fila", 4, 5, 1, &items, &count) == MR_OK);
    EXPECT(count == 0 && items == NULL);

    EXPECT(mr_store_list_pop(&db, "fila", 4, false, &got, &had) == MR_OK);
    EXPECT(had == true && got.data[0] == 'c');
    mr_bytes_free(&got);
    EXPECT(mr_store_list_pop(&db, "fila", 4, true, &got, &had) == MR_OK);
    EXPECT(had == true && got.data[0] == 'b');
    mr_bytes_free(&got);
    EXPECT(mr_store_list_pop(&db, "fila", 4, true, &got, &had) == MR_OK);
    EXPECT(had == true && got.data[0] == 'a');
    mr_bytes_free(&got);
    EXPECT(mr_store_list_pop(&db, "fila", 4, true, &got, &had) == MR_OK);
    EXPECT(had == false);
    EXPECT(mr_store_exists(&db, "fila", 4, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_list_range(&db, "fila", 4, 0, -1, &items, &count) == MR_OK);
    EXPECT(count == 0);

    EXPECT(mr_store_set(&db, "texto", 5, "oi", 2) == MR_OK);
    EXPECT(mr_store_list_push(&db, "texto", 5, true, "z", 1, &length) == MR_ERR_TYPE);
    EXPECT(mr_store_get_copy(&db, "texto", 5, &got) == MR_OK);
    EXPECT(got.length == 2);
    mr_bytes_free(&got);
    EXPECT(mr_store_list_push(&db, "fila", 4, true, "z", 1, &length) == MR_OK);
    EXPECT(mr_store_add(&db, "fila", 4, 1, &ttl) == MR_ERR_TYPE);

    EXPECT(mr_store_expire(&db, "fila", 4, 40, &applied) == MR_OK);
    EXPECT(mr_store_list_push(&db, "fila", 4, false, "y", 1, &length) == MR_OK);
    EXPECT(mr_store_ttl(&db, "fila", 4, &ttl) == MR_OK);
    EXPECT(ttl == 40);
    EXPECT(mr_store_set(&db, "fila", 4, "sumiu", 5) == MR_OK);
    EXPECT(mr_store_ttl(&db, "fila", 4, &ttl) == MR_OK);
    EXPECT(ttl == -1);
    EXPECT(mr_store_get_copy(&db, "fila", 4, &got) == MR_OK);
    EXPECT(got.length == 5);
    mr_bytes_free(&got);

    EXPECT(mr_store_get_stats(&db, &stats) == MR_OK);
    EXPECT(stats.estimate_bytes >= stats.used_bytes);

    expect_wire(&db, "LPUSH ordem a", ":1\r\n");
    expect_wire(&db, "LPUSH ordem b", ":2\r\n");
    expect_wire(&db, "RPUSH ordem c", ":3\r\n");
    expect_wire(&db, "LRANGE ordem 0 -1", "*3\r\n$1\r\nb\r\n$1\r\na\r\n$1\r\nc\r\n");
    expect_wire(&db, "LRANGE ordem -1 -1", "*1\r\n$1\r\nc\r\n");
    expect_wire(&db, "LRANGE ordem 2 0", "*0\r\n");
    expect_wire(&db, "LRANGE ausente 0 -1", "*0\r\n");
    expect_wire(&db, "LPOP ordem", "$1\r\nb\r\n");
    expect_wire(&db, "RPOP ordem", "$1\r\nc\r\n");
    expect_wire(&db, "LPOP ordem", "$1\r\na\r\n");
    expect_wire(&db, "LPOP ordem", "$-1\r\n");
    expect_wire(&db, "LRANGE ordem 0 -1", "*0\r\n");
    expect_wire(&db, "LPUSH texto z", "-ERR wrong type\r\n");
    expect_wire(&db, "LRANGE texto 0 -1", "-ERR wrong type\r\n");
    expect_wire(&db, "LPUSH ordem", "-ERR wrong number of arguments\r\n");
    expect_wire(&db, "LRANGE ordem a b", "-ERR invalid integer\r\n");

    mr_alloc_fail_next();
    EXPECT(mr_store_list_push(&db, "nova", 4, false, "q", 1, &length) == MR_ERR_NOMEM);
    mr_alloc_reset_fail();
    EXPECT(mr_store_exists(&db, "nova", 4, &exists) == MR_OK);
    EXPECT(exists == false);

    EXPECT(mr_store_list_push(&db, "ok", 2, false, "q", 1, &length) == MR_OK);
    mr_alloc_fail_next();
    EXPECT(mr_store_list_push(&db, "ok", 2, false, "r", 1, &length) == MR_ERR_NOMEM);
    mr_alloc_reset_fail();
    EXPECT(mr_store_list_range(&db, "ok", 2, 0, -1, &items, &count) == MR_OK);
    EXPECT(count == 1 && items[0].data[0] == 'q');
    free_items(items, count);

    mr_store_destroy(&db);
}

static void test_list_lru(void)
{
    mr_datastore db = {0};
    bool exists = false;
    size_t length = 0;

    EXPECT(mr_store_init(&db, 4) == MR_OK);
    EXPECT(mr_store_set_policy(&db, MR_EVICT_ALLKEYS_LRU) == MR_OK);
    EXPECT(mr_store_list_push(&db, "a", 1, false, "x", 1, &length) == MR_OK);
    EXPECT(mr_store_list_push(&db, "b", 1, false, "y", 1, &length) == MR_OK);
    EXPECT(mr_store_list_push(&db, "c", 1, false, "z", 1, &length) == MR_OK);
    EXPECT(mr_store_exists(&db, "a", 1, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_exists(&db, "b", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_exists(&db, "c", 1, &exists) == MR_OK);
    EXPECT(exists == true);

    EXPECT(mr_store_list_push(&db, "grande", 6, false, "12345", 5, &length) == MR_ERR_LIMIT);
    EXPECT(mr_store_exists(&db, "b", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    mr_store_destroy(&db);
}

int test_types(void)
{
    mr_store_set_now_fn(fake_now);
    test_integer();
    test_list();
    test_list_lru();
    mr_store_set_now_fn(NULL);
    return mr_test_report("types");
}
