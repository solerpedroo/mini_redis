#include "commands/executor.h"
#include "commands/parser.h"
#include "common/alloc.h"
#include "core/datastore.h"
#include "test_util.h"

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

    if (mr_parse_command(line, strlen(line), &cmd) != MR_OK) {
        EXPECT(0);
        return;
    }
    if (mr_execute_command(db, &cmd, &response) != MR_OK) {
        EXPECT(0);
        mr_command_destroy(&cmd);
        mr_response_destroy(&response);
        return;
    }
    mr_command_destroy(&cmd);
    if (mr_response_encode(&response, &wire) != MR_OK) {
        EXPECT(0);
        mr_response_destroy(&response);
        return;
    }
    mr_response_destroy(&response);
    if (wire.length != n || wire.data == NULL || memcmp(wire.data, expected, n) != 0) {
        EXPECT(0);
    }
    mr_bytes_free(&wire);
}

static void test_ttl_commands(void)
{
    mr_datastore db = {0};
    int64_t ttl = 0;
    bool applied = false;
    bool cleared = false;
    bool exists = true;
    mr_bytes got = {0};
    mr_store_stats stats = {0};

    g_now = 1000;
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_set(&db, "nome", 4, "Ana", 3) == MR_OK);
    EXPECT(mr_store_ttl(&db, "nome", 4, &ttl) == MR_OK);
    EXPECT(ttl == -1);
    EXPECT(mr_store_ttl(&db, "ausente", 7, &ttl) == MR_OK);
    EXPECT(ttl == -2);
    EXPECT(mr_store_expire(&db, "ausente", 7, 10, &applied) == MR_OK);
    EXPECT(applied == false);
    EXPECT(mr_store_persist(&db, "ausente", 7, &cleared) == MR_OK);
    EXPECT(cleared == false);

    EXPECT(mr_store_expire(&db, "nome", 4, 10, &applied) == MR_OK);
    EXPECT(applied == true);
    EXPECT(mr_store_ttl(&db, "nome", 4, &ttl) == MR_OK);
    EXPECT(ttl == 10);

    g_now = 1000 + 1500;
    EXPECT(mr_store_ttl(&db, "nome", 4, &ttl) == MR_OK);
    EXPECT(ttl == 8);

    g_now = 1000 + 9500;
    EXPECT(mr_store_ttl(&db, "nome", 4, &ttl) == MR_OK);
    EXPECT(ttl == 0);
    EXPECT(mr_store_exists(&db, "nome", 4, &exists) == MR_OK);
    EXPECT(exists == true);

    g_now = 1000 + 10000;
    EXPECT(mr_store_get_copy(&db, "nome", 4, &got) == MR_ERR_NOT_FOUND);
    EXPECT(mr_store_del(&db, "nome", 4, &applied) == MR_OK);
    EXPECT(applied == false);
    EXPECT(mr_store_ttl(&db, "nome", 4, &ttl) == MR_OK);
    EXPECT(ttl == -2);

    EXPECT(mr_store_set(&db, "nome", 4, "Ana", 3) == MR_OK);
    EXPECT(mr_store_expire(&db, "nome", 4, 30, &applied) == MR_OK);
    EXPECT(mr_store_set(&db, "nome", 4, "Bia", 3) == MR_OK);
    EXPECT(mr_store_ttl(&db, "nome", 4, &ttl) == MR_OK);
    EXPECT(ttl == -1);

    EXPECT(mr_store_expire(&db, "nome", 4, 30, &applied) == MR_OK);
    EXPECT(mr_store_persist(&db, "nome", 4, &cleared) == MR_OK);
    EXPECT(cleared == true);
    EXPECT(mr_store_persist(&db, "nome", 4, &cleared) == MR_OK);
    EXPECT(cleared == false);
    EXPECT(mr_store_ttl(&db, "nome", 4, &ttl) == MR_OK);
    EXPECT(ttl == -1);

    EXPECT(mr_store_expire(&db, "nome", 4, 0, &applied) == MR_OK);
    EXPECT(applied == true);
    EXPECT(mr_store_exists(&db, "nome", 4, &exists) == MR_OK);
    EXPECT(exists == false);

    g_now = 0;
    EXPECT(mr_store_set(&db, "k", 1, "v", 1) == MR_OK);
    EXPECT(mr_store_expire(&db, "k", 1, 2, &applied) == MR_OK);
    g_now = 500;
    EXPECT(mr_store_ttl(&db, "k", 1, &ttl) == MR_OK);
    EXPECT(ttl == 1);

    EXPECT(mr_store_get_stats(&db, &stats) == MR_OK);
    EXPECT(stats.keys >= 1);
    EXPECT(stats.estimate_bytes > stats.used_bytes);
    EXPECT(stats.policy == MR_EVICT_NOEVICTION);

    expect_wire(&db, "TTL k", ":1\r\n");
    expect_wire(&db, "PERSIST k", ":1\r\n");
    expect_wire(&db, "TTL k", ":-1\r\n");
    expect_wire(&db, "EXPIRE k 0", ":1\r\n");
    expect_wire(&db, "GET k", "$-1\r\n");
    expect_wire(&db, "EXPIRE k 5", ":0\r\n");
    expect_wire(&db, "TTL sumiu", ":-2\r\n");
    expect_wire(&db, "EXPIRE k abc", "-ERR invalid integer\r\n");
    expect_wire(&db, "EXPIRE k", "-ERR wrong number of arguments\r\n");

    mr_store_destroy(&db);
}

static void test_active_expire(void)
{
    mr_datastore db = {0};
    mr_store_stats stats = {0};
    bool exists = false;
    int i;
    int sweep;

    g_now = 1000;
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    for (i = 0; i < 10; i++) {
        char key[8];
        int n = snprintf(key, sizeof key, "e%d", i);
        EXPECT(n > 0);
        EXPECT(mr_store_set(&db, key, (size_t)n, "x", 1) == MR_OK);
        EXPECT(mr_store_expire(&db, key, (size_t)n, 5, &exists) == MR_OK);
    }
    EXPECT(mr_store_set(&db, "live", 4, "z", 1) == MR_OK);
    g_now = 1000 + 5000;
    for (sweep = 0; sweep < 80; sweep++) {
        EXPECT(mr_store_exists(&db, "live", 4, &exists) == MR_OK);
        EXPECT(exists == true);
    }
    for (i = 0; i < 10; i++) {
        char key[8];
        int n = snprintf(key, sizeof key, "e%d", i);
        EXPECT(mr_store_exists(&db, key, (size_t)n, &exists) == MR_OK);
        EXPECT(exists == false);
    }
    EXPECT(mr_store_get_stats(&db, &stats) == MR_OK);
    EXPECT(stats.expired_keys >= 10);
    EXPECT(mr_store_exists(&db, "live", 4, &exists) == MR_OK);
    EXPECT(exists == true);
    mr_store_destroy(&db);
}

static void test_lru(void)
{
    mr_datastore db = {0};
    mr_store_stats stats = {0};
    bool exists = false;
    mr_bytes got = {0};

    EXPECT(mr_store_init(&db, 4) == MR_OK);

    EXPECT(mr_store_set(&db, "a", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "b", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "c", 1, "1", 1) == MR_ERR_LIMIT);
    EXPECT(mr_store_exists(&db, "a", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_exists(&db, "b", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    mr_store_destroy(&db);

    EXPECT(mr_store_init(&db, 4) == MR_OK);
    EXPECT(mr_store_set_policy(&db, MR_EVICT_ALLKEYS_LRU) == MR_OK);
    EXPECT(mr_store_set(&db, "a", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "b", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_get_copy(&db, "a", 1, &got) == MR_OK);
    mr_bytes_free(&got);
    EXPECT(mr_store_set(&db, "c", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_exists(&db, "b", 1, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_exists(&db, "a", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_exists(&db, "c", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_get_stats(&db, &stats) == MR_OK);
    EXPECT(stats.evicted_keys == 1);
    mr_store_destroy(&db);

    EXPECT(mr_store_init(&db, 4) == MR_OK);
    EXPECT(mr_store_set_policy(&db, MR_EVICT_ALLKEYS_LRU) == MR_OK);
    EXPECT(mr_store_set(&db, "a", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "b", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_exists(&db, "a", 1, &exists) == MR_OK);
    EXPECT(mr_store_set(&db, "c", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_exists(&db, "b", 1, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_exists(&db, "a", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    mr_store_destroy(&db);

    /* Apagar a cauda e a cabeça não pode corromper a próxima vítima. */
    EXPECT(mr_store_init(&db, 4) == MR_OK);
    EXPECT(mr_store_set_policy(&db, MR_EVICT_ALLKEYS_LRU) == MR_OK);
    EXPECT(mr_store_set(&db, "a", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "b", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_del(&db, "b", 1, &exists) == MR_OK);
    EXPECT(mr_store_set(&db, "c", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "d", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_exists(&db, "a", 1, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_exists(&db, "c", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_exists(&db, "d", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    mr_store_destroy(&db);

    EXPECT(mr_store_init(&db, 4) == MR_OK);
    EXPECT(mr_store_set_policy(&db, MR_EVICT_ALLKEYS_LRU) == MR_OK);
    EXPECT(mr_store_set(&db, "a", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "b", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_del(&db, "a", 1, &exists) == MR_OK);
    EXPECT(mr_store_set(&db, "c", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "d", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_exists(&db, "b", 1, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_exists(&db, "c", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    mr_store_destroy(&db);

    EXPECT(mr_store_init(&db, 4) == MR_OK);
    EXPECT(mr_store_set_policy(&db, MR_EVICT_ALLKEYS_LRU) == MR_OK);
    EXPECT(mr_store_set(&db, "a", 1, "1", 1) == MR_OK);
    EXPECT(mr_store_set(&db, "bb", 2, "123", 3) == MR_ERR_LIMIT);
    EXPECT(mr_store_get_copy(&db, "a", 1, &got) == MR_OK);
    EXPECT(got.length == 1 && got.data[0] == '1');
    mr_bytes_free(&got);
    EXPECT(mr_store_get_stats(&db, &stats) == MR_OK);
    EXPECT(stats.evicted_keys == 0);

    mr_alloc_fail_next();
    EXPECT(mr_store_set(&db, "c", 1, "1", 1) == MR_ERR_NOMEM);
    mr_alloc_reset_fail();
    EXPECT(mr_store_exists(&db, "a", 1, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_get_stats(&db, &stats) == MR_OK);
    EXPECT(stats.evicted_keys == 0);
    mr_store_destroy(&db);
}

int test_cache(void)
{
    mr_store_set_now_fn(fake_now);
    test_ttl_commands();
    test_active_expire();
    test_lru();
    mr_store_set_now_fn(NULL);
    return mr_test_report("cache");
}
