#include "commands/parser.h"

#include "common/alloc.h"

#include <string.h>

static int is_space(unsigned char ch)
{
    /* '\n' também separa, caso o chamador não tenha cortado a linha. */
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

static mr_status buf_putc(char **buf, size_t *len, size_t *cap, unsigned char ch)
{
    if (*len + 1 >= *cap) {
        size_t next = (*cap == 0) ? 16 : (*cap * 2);
        char *grown;

        if (next < *cap || next > MR_LINE_MAX_BYTES + 1) {
            return MR_ERR_LIMIT;
        }
        grown = mr_realloc(*buf, next);
        if (grown == NULL) {
            return MR_ERR_NOMEM;
        }
        *buf = grown;
        *cap = next;
    }
    (*buf)[*len] = (char)ch;
    *len += 1;
    (*buf)[*len] = '\0';
    return MR_OK;
}

static mr_status push_arg(mr_command *cmd, char *owned, size_t len)
{
    if (cmd->argc >= MR_CMD_MAX_ARGS) {
        return MR_ERR_LIMIT;
    }
    cmd->args[cmd->argc] = owned;
    cmd->arg_len[cmd->argc] = len;
    cmd->argc++;
    return MR_OK;
}

/* Garante um buffer mesmo para o argumento vazio "". */
static mr_status finish_arg(mr_command *cmd, char *buf, size_t len)
{
    mr_status status;

    if (buf == NULL) {
        buf = mr_malloc(1);
        if (buf == NULL) {
            return MR_ERR_NOMEM;
        }
        buf[0] = '\0';
        len = 0;
    }
    status = push_arg(cmd, buf, len);
    if (status != MR_OK) {
        /* push não ficou com o ponteiro; evita vazar e evita free duplo. */
        mr_free(buf);
    }
    return status;
}

static int decode_escape(unsigned char ch, unsigned char *out)
{
    switch (ch) {
    case '\\':
        *out = '\\';
        return 1;
    case '"':
        *out = '"';
        return 1;
    case 'n':
        *out = '\n';
        return 1;
    case 'r':
        *out = '\r';
        return 1;
    case 't':
        *out = '\t';
        return 1;
    default:
        return 0;
    }
}

static mr_status parse_quoted(const char *line, size_t length, size_t *index, mr_command *cmd)
{
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    size_t i = *index + 1; /* pula a aspas de abertura */
    mr_status status;

    while (i < length) {
        unsigned char ch = (unsigned char)line[i++];

        if (ch == '"') {
            *index = i;
            return finish_arg(cmd, buf, len);
        }
        if (ch == '\\') {
            unsigned char decoded;
            if (i >= length || !decode_escape((unsigned char)line[i], &decoded)) {
                mr_free(buf);
                return MR_ERR_INVALID;
            }
            i++;
            ch = decoded;
        }
        status = buf_putc(&buf, &len, &cap, ch);
        if (status != MR_OK) {
            mr_free(buf);
            return status;
        }
    }

    mr_free(buf);
    return MR_ERR_INVALID;
}

static mr_status parse_bare(const char *line, size_t length, size_t *index, mr_command *cmd)
{
    char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;
    size_t i = *index;
    mr_status status;

    while (i < length && !is_space((unsigned char)line[i])) {
        unsigned char ch = (unsigned char)line[i];

        if (ch == '"') {
            mr_free(buf);
            return MR_ERR_INVALID;
        }
        if (ch == '\\') {
            unsigned char decoded;
            i++;
            if (i >= length || !decode_escape((unsigned char)line[i], &decoded)) {
                mr_free(buf);
                return MR_ERR_INVALID;
            }
            ch = decoded;
        }
        status = buf_putc(&buf, &len, &cap, ch);
        if (status != MR_OK) {
            mr_free(buf);
            return status;
        }
        i++;
    }

    *index = i;
    return finish_arg(cmd, buf, len);
}

void mr_command_destroy(mr_command *cmd)
{
    size_t i;

    if (cmd == NULL) {
        return;
    }
    for (i = 0; i < cmd->argc && i < MR_CMD_MAX_ARGS; i++) {
        mr_free(cmd->args[i]);
        cmd->args[i] = NULL;
        cmd->arg_len[i] = 0;
    }
    cmd->argc = 0;
}

mr_status mr_parse_command(const char *line, size_t length, mr_command *out)
{
    size_t i = 0;

    if (out == NULL || line == NULL) {
        return MR_ERR_INVALID;
    }
    if (out->argc != 0) {
        return MR_ERR_INVALID;
    }
    if (length > MR_LINE_MAX_BYTES) {
        return MR_ERR_LIMIT;
    }

    while (i < length) {
        mr_status status;

        while (i < length && is_space((unsigned char)line[i])) {
            i++;
        }
        if (i >= length) {
            break;
        }

        if (line[i] == '"') {
            status = parse_quoted(line, length, &i, out);
        } else {
            status = parse_bare(line, length, &i, out);
        }
        if (status != MR_OK) {
            mr_command_destroy(out);
            return status;
        }
        /* "ab""cd" não é um argumento só: falta separador. */
        if (i < length && !is_space((unsigned char)line[i])) {
            mr_command_destroy(out);
            return MR_ERR_INVALID;
        }
    }

    if (out->argc == 0) {
        return MR_ERR_INVALID;
    }
    return MR_OK;
}
