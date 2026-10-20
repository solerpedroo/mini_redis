#include "test_util.h"

#include "commands/executor.h"
#include "commands/parser.h"
#include "common/alloc.h"
#include "core/datastore.h"

#include <string.h>

static void expect_arg(const mr_command *cmd, size_t index, const void *text, size_t len)
{
    if (index >= cmd->argc || cmd->args[index] == NULL || cmd->arg_len[index] != len ||
        memcmp(cmd->args[index], text, len) != 0) {
        EXPECT(0);
    }
}

static mr_status parse_line(mr_command *cmd, const char *line)
{
    return mr_parse_command(line, strlen(line), cmd);
}

static void test_parse_lines(void)
{
    mr_command cmd = {0};
    char many[80];
    size_t pos = 0;
    unsigned i;
    const char newline_value[] = {'a', '\n', 'b'};

    EXPECT(mr_parse_command(NULL, 0, &cmd) == MR_ERR_INVALID);
    EXPECT(mr_parse_command("PING", 4, NULL) == MR_ERR_INVALID);
    EXPECT(parse_line(&cmd, "   \t\r\n  ") == MR_ERR_INVALID);
    EXPECT(cmd.argc == 0);

    /* O tamanho é checado antes de ler a linha, então o buffer curto é seguro. */
    EXPECT(mr_parse_command("PING", MR_LINE_MAX_BYTES + 1, &cmd) == MR_ERR_LIMIT);
    EXPECT(cmd.argc == 0);

    EXPECT(parse_line(&cmd, "  \t PING \r\n") == MR_OK);
    EXPECT(cmd.argc == 1);
    expect_arg(&cmd, 0, "PING", 4);
    mr_command_destroy(&cmd);

    EXPECT(parse_line(&cmd, "SET   nome    Pedro") == MR_OK);
    EXPECT(cmd.argc == 3);
    expect_arg(&cmd, 0, "SET", 3);
    expect_arg(&cmd, 1, "nome", 4);
    expect_arg(&cmd, 2, "Pedro", 5);
    mr_command_destroy(&cmd);

    EXPECT(parse_line(&cmd, "SET nome \"Pedro Soler\"") == MR_OK);
    expect_arg(&cmd, 2, "Pedro Soler", 11);
    mr_command_destroy(&cmd);

    EXPECT(parse_line(&cmd, "SET k \"a\\\"b\"") == MR_OK);
    expect_arg(&cmd, 2, "a\"b", 3);
    mr_command_destroy(&cmd);

    EXPECT(parse_line(&cmd, "SET k \"a\\\\b\"") == MR_OK);
    expect_arg(&cmd, 2, "a\\b", 3);
    mr_command_destroy(&cmd);

    EXPECT(parse_line(&cmd, "SET k \"a\\nb\\r\\t\"") == MR_OK);
    EXPECT(cmd.arg_len[2] == 5);
    EXPECT(cmd.args[2][0] == 'a');
    EXPECT(cmd.args[2][1] == '\n');
    EXPECT(cmd.args[2][2] == 'b');
    EXPECT(cmd.args[2][3] == '\r');
    EXPECT(cmd.args[2][4] == '\t');
    mr_command_destroy(&cmd);

    EXPECT(parse_line(&cmd, "SET k a\\tb") == MR_OK);
    EXPECT(cmd.arg_len[2] == 3);
    EXPECT(cmd.args[2][0] == 'a' && cmd.args[2][1] == '\t' && cmd.args[2][2] == 'b');
    mr_command_destroy(&cmd);

    EXPECT(parse_line(&cmd, "SET k \"\"") == MR_OK);
    expect_arg(&cmd, 2, "", 0);
    mr_command_destroy(&cmd);

    EXPECT(parse_line(&cmd, "SET k \"abc") == MR_ERR_INVALID);
    EXPECT(cmd.argc == 0);
    EXPECT(parse_line(&cmd, "SET k \"abc\\") == MR_ERR_INVALID);
    EXPECT(parse_line(&cmd, "SET k \"\\q\"") == MR_ERR_INVALID);
    EXPECT(parse_line(&cmd, "SET k b\"c") == MR_ERR_INVALID);
    EXPECT(parse_line(&cmd, "\"ab\"\"cd\"") == MR_ERR_INVALID);
    /* Depois do erro o parser aceita uma linha nova. */
    EXPECT(parse_line(&cmd, "PING") == MR_OK);
    mr_command_destroy(&cmd);
    mr_command_destroy(&cmd);
    mr_command_destroy(NULL);

    for (i = 0; i < 17; i++) {
        if (i > 0) {
            many[pos++] = ' ';
        }
        many[pos++] = 'a';
    }
    many[pos] = '\0';
    EXPECT(mr_parse_command(many, pos, &cmd) == MR_ERR_LIMIT);
    EXPECT(cmd.argc == 0);

    mr_alloc_fail_next();
    EXPECT(parse_line(&cmd, "PING") == MR_ERR_NOMEM);
    EXPECT(cmd.argc == 0);
    mr_alloc_reset_fail();
    EXPECT(parse_line(&cmd, "PING") == MR_OK);
    mr_command_destroy(&cmd);

    /* Conferência local do valor com quebra de linha, sem passar pelo executor. */
    EXPECT(parse_line(&cmd, "SET k \"a\\nb\"") == MR_OK);
    expect_arg(&cmd, 2, newline_value, 3);
    mr_command_destroy(&cmd);
}

static int run_line(mr_datastore *db, const char *line, mr_response *out, mr_bytes *wire)
{
    mr_command cmd = {0};
    mr_status status = mr_parse_command(line, strlen(line), &cmd);

    if (status != MR_OK) {
        EXPECT(0);
        return 0;
    }
    status = mr_execute_command(db, &cmd, out);
    mr_command_destroy(&cmd);
    if (status != MR_OK) {
        EXPECT(0);
        return 0;
    }
    if (wire != NULL) {
        status = mr_response_encode(out, wire);
        if (status != MR_OK) {
            EXPECT(0);
            return 0;
        }
    }
    return 1;
}

static void expect_wire(mr_datastore *db, const char *line, const char *expected)
{
    mr_response response = {0};
    mr_bytes wire = {0};
    size_t n = strlen(expected);

    if (!run_line(db, line, &response, &wire)) {
        mr_response_destroy(&response);
        mr_bytes_free(&wire);
        return;
    }
    if (wire.length != n || wire.data == NULL || memcmp(wire.data, expected, n) != 0) {
        EXPECT(0);
    }
    mr_response_destroy(&response);
    mr_bytes_free(&wire);
}

static void test_commands(void)
{
    mr_datastore db = {0};
    mr_response response = {0};
    mr_bytes wire = {0};
    bool exists = true;

    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_execute_command(NULL, NULL, NULL) == MR_ERR_INVALID);
    EXPECT(mr_response_encode(NULL, &wire) == MR_ERR_INVALID);

    expect_wire(&db, "PING", "+PONG\r\n");
    expect_wire(&db, "ping", "+PONG\r\n");
    expect_wire(&db, "PING extra", "-ERR wrong number of arguments\r\n");
    expect_wire(&db, "SET nome \"Pedro\"", "+OK\r\n");
    expect_wire(&db, "GET nome", "$5\r\nPedro\r\n");
    expect_wire(&db, "GET ausente", "$-1\r\n");
    expect_wire(&db, "EXISTS nome", ":1\r\n");
    expect_wire(&db, "EXISTS ausente", ":0\r\n");
    expect_wire(&db, "SeT nome \"Ana Maria\"", "+OK\r\n");
    expect_wire(&db, "GET nome", "$9\r\nAna Maria\r\n");
    expect_wire(&db, "SET Nome \"outra\"", "+OK\r\n");
    expect_wire(&db, "GET Nome", "$5\r\noutra\r\n");
    expect_wire(&db, "GET nome", "$9\r\nAna Maria\r\n");
    expect_wire(&db, "SET vazio \"\"", "+OK\r\n");
    expect_wire(&db, "GET vazio", "$0\r\n\r\n");
    expect_wire(&db, "SET quebra \"a\\nb\"", "+OK\r\n");
    expect_wire(&db, "GET quebra", "$3\r\na\nb\r\n");
    expect_wire(&db, "SET nome", "-ERR wrong number of arguments\r\n");
    expect_wire(&db, "GET nome", "$9\r\nAna Maria\r\n");
    expect_wire(&db, "FOO bar", "-ERR unknown command\r\n");
    expect_wire(&db, "DEL nome", ":1\r\n");
    expect_wire(&db, "DEL nome", ":0\r\n");
    expect_wire(&db, "EXISTS nome", ":0\r\n");
    expect_wire(&db, "SET \"\" x", "-ERR invalid key\r\n");

    {
        mr_command cmd = {0};
        const char *oom_line = "SET nova valor";
        /* O parse aloca antes; a falha injetada tem de pegar o SET, não o parser. */
        EXPECT(mr_parse_command(oom_line, strlen(oom_line), &cmd) == MR_OK);
        mr_alloc_fail_next();
        EXPECT(mr_execute_command(&db, &cmd, &response) == MR_OK);
        EXPECT(response.kind == MR_RESP_ERROR);
        EXPECT(mr_response_encode(&response, &wire) == MR_OK);
        if (wire.length != strlen("-ERR out of memory\r\n") || wire.data == NULL ||
            memcmp(wire.data, "-ERR out of memory\r\n", wire.length) != 0) {
            EXPECT(0);
        }
        mr_command_destroy(&cmd);
    }
    mr_response_destroy(&response);
    mr_bytes_free(&wire);
    EXPECT(mr_store_exists(&db, "nova", 4, &exists) == MR_OK);
    EXPECT(exists == false);
    mr_alloc_reset_fail();

    mr_store_destroy(&db);
    mr_response_destroy(NULL);
    mr_bytes_free(NULL);
}

int test_parser(void)
{
    test_parse_lines();
    test_commands();
    return mr_test_report("parser");
}
