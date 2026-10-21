#include "commands/executor.h"
#include "commands/parser.h"
#include "core/datastore.h"
#include "test_util.h"

#include <string.h>

static int64_t g_now = 0;

static int64_t fake_now(void)
{
    return g_now;
}

static void exec(mr_datastore *db, const char *line, mr_response *out)
{
    mr_command cmd = {0};

    mr_response_destroy(out);
    EXPECT(mr_parse_command(line, strlen(line), &cmd) == MR_OK);
    EXPECT(mr_execute_command(db, &cmd, out) == MR_OK);
    mr_command_destroy(&cmd);
}

static int has_key(const mr_response *response, const char *key)
{
    size_t i;
    size_t len = strlen(key);

    for (i = 0; i < response->item_count; i++) {
        if (response->items[i].length == len &&
            memcmp(response->items[i].data, key, len) == 0) {
            return 1;
        }
    }
    return 0;
}

int test_admin(void)
{
    mr_datastore db = {0};
    mr_response response = {0};
    bool applied = false;

    g_now = 1000;
    mr_store_set_now_fn(fake_now);
    EXPECT(mr_store_init(&db, 0) == MR_OK);

    exec(&db, "DBSIZE", &response);
    EXPECT(response.kind == MR_RESP_INTEGER && response.integer == 0);
    exec(&db, "KEYS *", &response);
    EXPECT(response.kind == MR_RESP_ARRAY && response.item_count == 0);
    exec(&db, "KEYS nome", &response);
    EXPECT(response.kind == MR_RESP_ERROR);
    exec(&db, "DBSIZE 1", &response);
    EXPECT(response.kind == MR_RESP_ERROR);

    exec(&db, "SET a 1", &response);
    exec(&db, "SET b 22", &response);
    EXPECT(mr_store_expire(&db, "b", 1, 10, &applied) == MR_OK);
    exec(&db, "DBSIZE", &response);
    EXPECT(response.integer == 2);
    exec(&db, "KEYS *", &response);
    EXPECT(response.item_count == 2);
    EXPECT(has_key(&response, "a") && has_key(&response, "b"));

    g_now = 20000;
    exec(&db, "DBSIZE", &response);
    EXPECT(response.integer == 1);
    exec(&db, "KEYS *", &response);
    EXPECT(response.item_count == 1 && has_key(&response, "a"));

    exec(&db, "FLUSHALL", &response);
    EXPECT(response.kind == MR_RESP_STATUS);
    exec(&db, "DBSIZE", &response);
    EXPECT(response.integer == 0);
    exec(&db, "GET a", &response);
    EXPECT(response.kind == MR_RESP_NIL);
    exec(&db, "INFO", &response);
    EXPECT(response.text != NULL && strstr(response.text, "used_bytes=0\n") != NULL);
    EXPECT(strstr(response.text, "keys=0\n") != NULL);
    EXPECT(strstr(response.text, "commands=") != NULL);

    exec(&db, "SET a 1", &response);
    exec(&db, "DBSIZE", &response);
    EXPECT(response.integer == 1);

    mr_response_destroy(&response);
    mr_store_destroy(&db);
    mr_store_set_now_fn(NULL);
    return mr_test_report("admin");
}
