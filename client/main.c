#define _GNU_SOURCE

#include "commands/executor.h"
#include "common/alloc.h"
#include "network/network.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLI_TIMEOUT_MS 10000
#define CLI_LINE_CAP 8192

static void usage(void)
{
    fprintf(stderr,
            "uso: mini-redis-cli [--host 127.0.0.1] [--port 6379] [comando ...]\n"
            "\n"
            "Sem comando, abre um prompt. quit ou exit encerra sem ir ao servidor.\n"
            "Com comando, junta os argumentos por espaco, envia uma linha e sai.\n");
}

static int parse_port(const char *text, uint16_t *port)
{
    char *end = NULL;
    long value;

    errno = 0;
    value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || value < 1 || value > 65535) {
        return -1;
    }
    *port = (uint16_t)value;
    return 0;
}

static int is_local_quit(const char *line)
{
    return strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0 ||
           strcmp(line, "QUIT") == 0 || strcmp(line, "EXIT") == 0;
}

static int find_crlf(const unsigned char *buf, size_t len, size_t limit, size_t *at)
{
    size_t i;
    size_t n = len < limit ? len : limit;

    for (i = 0; i + 1 < n; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n') {
            *at = i;
            return 1;
        }
    }
    return 0;
}

static int parse_number(const unsigned char *text, size_t len, long long *out)
{
    char tmp[64];
    char *end = NULL;
    long long value;

    if (len == 0 || len >= sizeof tmp) {
        return 0;
    }
    memcpy(tmp, text, len);
    tmp[len] = '\0';
    errno = 0;
    value = strtoll(tmp, &end, 10);
    if (end == tmp || *end != '\0' || errno == ERANGE) {
        return 0;
    }
    *out = value;
    return 1;
}

/*
 * Se o buffer já tem uma resposta inteira, imprime e devolve o tamanho
 * consumido em *used. 0 significa "precisa de mais bytes". -1 é protocolo
 * inválido. Não assume que um recv traz a resposta toda.
 */
/* 1 = uma bulk completa, 0 = faltam bytes, -1 = framing inválido. */
static int take_bulk(const unsigned char *buf, size_t len, size_t *used)
{
    size_t crlf = 0;
    long long bulk_len;
    size_t header;
    size_t total;

    *used = 0;
    if (!find_crlf(buf, len, 512, &crlf)) {
        return len >= 512 ? -1 : 0;
    }
    if (buf[0] != '$') {
        return -1;
    }
    if (crlf < 1 || !parse_number(buf + 1, crlf - 1, &bulk_len)) {
        return -1;
    }
    header = crlf + 2;
    if (bulk_len < 0) {
        if (bulk_len != -1) {
            return -1;
        }
        fputs("(nil)\n", stdout);
        *used = header;
        return 1;
    }
    if ((unsigned long long)bulk_len > (unsigned long long)MR_RESPONSE_MAX_BYTES) {
        return -1;
    }
    total = header + (size_t)bulk_len + 2;
    if (len < total) {
        return 0;
    }
    if (buf[header + (size_t)bulk_len] != '\r' || buf[header + (size_t)bulk_len + 1] != '\n') {
        return -1;
    }
    if (bulk_len > 0) {
        fwrite(buf + header, 1, (size_t)bulk_len, stdout);
    }
    fputc('\n', stdout);
    *used = total;
    return 1;
}

static int take_response(const unsigned char *buf, size_t len, size_t *used)
{
    size_t crlf = 0;
    long long count;
    size_t header;
    size_t offset;
    long long i;

    *used = 0;
    if (len == 0) {
        return 0;
    }
    if (!find_crlf(buf, len, 512, &crlf)) {
        return len >= 512 ? -1 : 0;
    }

    header = crlf + 2;
    if (buf[0] == '+' || buf[0] == '-' || buf[0] == ':') {
        fwrite(buf + 1, 1, crlf - 1, stdout);
        fputc('\n', stdout);
        *used = header;
        return 1;
    }
    if (buf[0] == '$') {
        return take_bulk(buf, len, used);
    }
    if (buf[0] != '*') {
        return -1;
    }
    if (crlf < 1 || !parse_number(buf + 1, crlf - 1, &count) || count < 0) {
        return -1;
    }
    offset = header;
    for (i = 0; i < count; i++) {
        size_t one = 0;
        int ready;

        if (offset > len) {
            return -1;
        }
        ready = take_bulk(buf + offset, len - offset, &one);
        if (ready <= 0) {
            return ready;
        }
        offset += one;
    }
    if (count == 0) {
        fputs("(empty list)\n", stdout);
    }
    *used = offset;
    return 1;
}

static mr_status read_one_response(int fd)
{
    unsigned char *buf = NULL;
    size_t len = 0;
    size_t cap = 0;

    for (;;) {
        size_t used = 0;
        size_t nread = 0;
        unsigned char chunk[1024];
        int ready = take_response(buf, len, &used);
        mr_io_event event;
        unsigned char *grown;
        size_t next;

        if (ready < 0) {
            fprintf(stderr, "resposta invalida\n");
            mr_free(buf);
            return MR_ERR_INVALID;
        }
        if (ready == 1) {
            if (used > len) {
                mr_free(buf);
                return MR_ERR_INVALID;
            }
            fflush(stdout);
            mr_free(buf);
            return MR_OK;
        }

        event = mr_socket_recv(fd, chunk, sizeof chunk, &nread);
        if (event == MR_IO_INTERRUPTED) {
            continue;
        }
        if (event == MR_IO_TIMEOUT) {
            fprintf(stderr, "tempo esgotado esperando a resposta\n");
            mr_free(buf);
            return MR_ERR_IO;
        }
        if (event != MR_IO_DATA) {
            fprintf(stderr, "conexao fechada antes da resposta\n");
            mr_free(buf);
            return MR_ERR_IO;
        }
        if (len > MR_RESPONSE_MAX_BYTES || nread > MR_RESPONSE_MAX_BYTES - len) {
            fprintf(stderr, "resposta grande demais\n");
            mr_free(buf);
            return MR_ERR_LIMIT;
        }
        next = cap == 0 ? 256 : cap;
        while (next < len + nread) {
            if (next > MR_RESPONSE_MAX_BYTES / 2) {
                next = len + nread;
                break;
            }
            next *= 2;
        }
        grown = mr_realloc(buf, next);
        if (grown == NULL) {
            mr_free(buf);
            return MR_ERR_NOMEM;
        }
        buf = grown;
        cap = next;
        memcpy(buf + len, chunk, nread);
        len += nread;
    }
}

static mr_status send_command(int fd, const char *line, size_t len)
{
    mr_status status = mr_socket_send_all(fd, line, len);
    if (status != MR_OK) {
        return status;
    }
    return mr_socket_send_all(fd, "\n", 1);
}

static int repl(int fd)
{
    char line[CLI_LINE_CAP];

    for (;;) {
        size_t n;

        fputs("> ", stderr);
        fflush(stderr);
        if (fgets(line, (int)sizeof line, stdin) == NULL) {
            fputc('\n', stderr);
            return feof(stdin) ? 0 : 1;
        }
        if (strchr(line, '\n') == NULL) {
            int ch;
            fprintf(stderr, "linha longa demais\n");
            while ((ch = getchar()) != '\n' && ch != EOF) {
            }
            continue;
        }
        n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            line[--n] = '\0';
        }
        if (n == 0) {
            continue;
        }
        if (is_local_quit(line)) {
            return 0;
        }
        if (send_command(fd, line, n) != MR_OK || read_one_response(fd) != MR_OK) {
            return 1;
        }
    }
}

static int one_shot(int fd, int argc, char **argv)
{
    size_t total = 0;
    size_t used = 0;
    char *line;
    int i;
    int rc = 1;

    for (i = 0; i < argc; i++) {
        size_t n = strlen(argv[i]);
        if (n > SIZE_MAX - total - 2) {
            return 1;
        }
        total += n + (i > 0 ? 1 : 0);
    }
    line = mr_malloc(total + 1);
    if (line == NULL) {
        return 1;
    }
    for (i = 0; i < argc; i++) {
        size_t n = strlen(argv[i]);
        if (i > 0) {
            line[used++] = ' ';
        }
        memcpy(line + used, argv[i], n);
        used += n;
    }
    line[used] = '\0';
    if (send_command(fd, line, used) == MR_OK && read_one_response(fd) == MR_OK) {
        rc = 0;
    }
    mr_free(line);
    return rc;
}

int main(int argc, char **argv)
{
    const char *host = "127.0.0.1";
    uint16_t port = 6379;
    int fd = -1;
    int i;
    int rc;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        }
        if (strcmp(argv[i], "--host") == 0 || strcmp(argv[i], "--port") == 0) {
            if (i + 1 >= argc) {
                usage();
                return 1;
            }
            if (strcmp(argv[i], "--host") == 0) {
                host = argv[++i];
            } else if (parse_port(argv[++i], &port) != 0) {
                fprintf(stderr, "porta invalida\n");
                return 1;
            }
            continue;
        }
        if (argv[i][0] == '-') {
            fprintf(stderr, "opcao desconhecida: %s\n", argv[i]);
            usage();
            return 1;
        }
        break;
    }

    if (mr_tcp_connect(host, port, &fd) != MR_OK) {
        return 1;
    }
    if (mr_socket_set_timeouts(fd, CLI_TIMEOUT_MS, CLI_TIMEOUT_MS) != MR_OK) {
        mr_socket_close(fd);
        return 1;
    }

    if (i < argc) {
        rc = one_shot(fd, argc - i, argv + i);
    } else {
        rc = repl(fd);
    }
    mr_socket_close(fd);
    return rc;
}
