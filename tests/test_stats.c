#include "commands/executor.h"
#include "commands/parser.h"
#include "core/datastore.h"
#include "test_util.h"

#include <string.h>

static void exec(mr_datastore *db, const char *line, mr_response *out)
{
    mr_command cmd = {0};

    EXPECT(mr_parse_command(line, strlen(line), &cmd) == MR_OK);
    EXPECT(mr_execute_command(db, &cmd, out) == MR_OK);
    mr_command_destroy(&cmd);
}

static int has(const mr_response *response, const char *needle)
{
    return response->text != NULL && strstr(response->text, needle) != NULL;
}

int test_stats(void)
{
    mr_datastore db = {0};
    mr_response response = {0};
    mr_store_stats stats;

    EXPECT(mr_store_init(&db, 0) == MR_OK);
    exec(&db, "SET nome Ana", &response);
    mr_response_destroy(&response);
    exec(&db, "GET nome", &response);
    mr_response_destroy(&response);
    exec(&db, "GET ausente", &response);
    mr_response_destroy(&response);

    exec(&db, "INFO", &response);
    EXPECT(response.kind == MR_RESP_BULK);
    EXPECT(has(&response, "keys=1\n"));
    EXPECT(has(&response, "used_bytes=7\n"));
    EXPECT(has(&response, "policy=noeviction\n"));
    EXPECT(has(&response, "commands=3\n"));
    EXPECT(has(&response, "hits=1\n"));
    EXPECT(has(&response, "misses=1\n"));
    mr_response_destroy(&response);

    exec(&db, "STATS", &response);
    EXPECT(response.kind == MR_RESP_BULK);
    EXPECT(has(&response, "keys=1\n"));
    EXPECT(has(&response, "hits=1\n"));
    EXPECT(has(&response, "misses=1\n"));
    EXPECT(has(&response, "commands=4\n"));
    mr_response_destroy(&response);

    exec(&db, "INFO extra", &response);
    EXPECT(response.kind == MR_RESP_ERROR);
    mr_response_destroy(&response);

    EXPECT(mr_store_set_policy(&db, MR_EVICT_ALLKEYS_LRU) == MR_OK);
    exec(&db, "info", &response);
    EXPECT(has(&response, "policy=allkeys-lru\n"));
    mr_response_destroy(&response);

    EXPECT(mr_store_get_stats(&db, &stats) == MR_OK);
    EXPECT(stats.keys == 1);
    EXPECT(stats.hits == 1);
    EXPECT(stats.misses == 1);
    EXPECT(stats.commands >= 5);

    mr_store_destroy(&db);
    return mr_test_report("stats");
}
