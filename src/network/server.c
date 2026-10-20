#define _GNU_SOURCE

#include "network/server.h"

#include "commands/executor.h"
#include "commands/parser.h"
#include "common/alloc.h"
#include "common/log.h"
#include "network/network.h"

#include <signal.h>
#include <string.h>

/* Um cliente ocioso não pode ocupar o único atendimento para sempre. */
#define MR_CLIENT_TIMEOUT_MS 30000

static volatile sig_atomic_t g_stop = 0;

void mr_server_request_stop(mr_server *server)
{
    (void)server;
    g_stop = 1;
}

static int stop_requested(void)
{
    return g_stop != 0;
}

static mr_status send_literal(int fd, const char *text)
{
    return mr_socket_send_all(fd, text, strlen(text));
}

/*
 * Executa uma linha já sem o '\n'. Erro de sintaxe vira -ERR e a conexão
 * continua. Falha de envio encerra só este cliente.
 */
static mr_status handle_line(mr_server *server, int fd, const char *line, size_t line_len)
{
    mr_command cmd = {0};
    mr_response response = {0};
    mr_bytes wire = {0};
    mr_status status;

    status = mr_parse_command(line, line_len, &cmd);
    if (status != MR_OK) {
        return send_literal(fd, "-ERR invalid command\r\n");
    }

    status = mr_execute_command(server->db, &cmd, &response);
    mr_command_destroy(&cmd);
    if (status != MR_OK) {
        mr_response_destroy(&response);
        return send_literal(fd, "-ERR out of memory\r\n");
    }

    status = mr_response_encode(&response, &wire);
    mr_response_destroy(&response);
    if (status != MR_OK || wire.data == NULL) {
        mr_bytes_free(&wire);
        return send_literal(fd, "-ERR out of memory\r\n");
    }

    status = mr_socket_send_all(fd, wire.data, wire.length);
    mr_bytes_free(&wire);
    return status;
}

/* Tira do buffer toda linha completa. Devolve -1 para fechar o cliente. */
static int drain_lines(mr_server *server, int fd, unsigned char *buf, size_t *len)
{
    size_t start = 0;

    while (start < *len) {
        size_t i;
        size_t line_len;
        int found = 0;

        for (i = start; i < *len; i++) {
            if (buf[i] == '\n') {
                found = 1;
                break;
            }
        }
        if (!found) {
            break;
        }

        line_len = i - start;
        if (line_len > 0 && buf[start + line_len - 1] == '\r') {
            line_len--;
        }
        if (handle_line(server, fd, (const char *)(buf + start), line_len) != MR_OK) {
            return -1;
        }
        start = i + 1;
    }

    if (start > 0) {
        memmove(buf, buf + start, *len - start);
        *len -= start;
    }
    /*
     * Encheu o teto sem '\n'. Fechar é mais simples do que tentar
     * resincronizar o framing no meio de uma linha gigante.
     */
    if (*len >= server->max_line_bytes) {
        (void)send_literal(fd, "-ERR line too long\r\n");
        return -1;
    }
    return 0;
}

static void serve_client(mr_server *server, int fd)
{
    unsigned char *buf;
    size_t len = 0;

    buf = mr_malloc(server->max_line_bytes);
    if (buf == NULL) {
        mr_log(MR_LOG_ERROR, "sem memoria para o buffer da conexao");
        return;
    }
    if (mr_socket_set_timeouts(fd, MR_CLIENT_TIMEOUT_MS, MR_CLIENT_TIMEOUT_MS) != MR_OK) {
        mr_free(buf);
        return;
    }

    while (!stop_requested()) {
        size_t space;
        size_t nread = 0;
        mr_io_event event;

        if (len >= server->max_line_bytes) {
            (void)send_literal(fd, "-ERR line too long\r\n");
            break;
        }
        space = server->max_line_bytes - len;
        event = mr_socket_recv(fd, buf + len, space, &nread);
        if (event == MR_IO_INTERRUPTED) {
            continue;
        }
        if (event == MR_IO_TIMEOUT) {
            mr_log(MR_LOG_DEBUG, "cliente ocioso desconectado");
            break;
        }
        if (event != MR_IO_DATA) {
            break;
        }
        len += nread;
        if (drain_lines(server, fd, buf, &len) != 0) {
            break;
        }
    }

    mr_free(buf);
}

mr_status mr_server_init(mr_server *server, const mr_server_config *cfg, mr_datastore *db)
{
    const char *address;
    size_t max_line;
    size_t address_len;
    int fd = -1;
    mr_status status;

    if (server == NULL || cfg == NULL || db == NULL || server->listening) {
        return MR_ERR_INVALID;
    }

    address = cfg->bind_address != NULL ? cfg->bind_address : "127.0.0.1";
    address_len = strlen(address);
    if (address_len == 0 || address_len >= sizeof server->bind_address) {
        return MR_ERR_INVALID;
    }
    if (cfg->port == 0) {
        return MR_ERR_INVALID;
    }

    max_line = cfg->max_line_bytes == 0 ? MR_LINE_MAX_BYTES : cfg->max_line_bytes;
    if (max_line < 64 || max_line > MR_LINE_MAX_BYTES) {
        return MR_ERR_LIMIT;
    }

    status = mr_tcp_listen(address, cfg->port, cfg->allow_public, &fd);
    if (status != MR_OK) {
        return status;
    }

    memcpy(server->bind_address, address, address_len + 1);
    server->db = db;
    server->listen_fd = fd;
    server->listening = 1;
    server->port = cfg->port;
    server->max_line_bytes = max_line;
    server->max_clients = cfg->max_clients == 0 ? 128 : cfg->max_clients;
    server->worker_threads = cfg->worker_threads == 0 ? 1 : cfg->worker_threads;
    if (server->worker_threads > 1) {
        mr_log(MR_LOG_INFO,
               "worker_threads=%zu ignorado nesta fase; atendimento sequencial",
               server->worker_threads);
    }
    return MR_OK;
}

mr_status mr_server_run(mr_server *server)
{
    if (server == NULL || !server->listening || server->db == NULL) {
        return MR_ERR_INVALID;
    }

    mr_log(MR_LOG_INFO, "escutando %s:%u", server->bind_address, (unsigned)server->port);
    while (!stop_requested()) {
        int client_fd = -1;
        mr_io_event event = mr_tcp_accept(server->listen_fd, &client_fd);

        if (event == MR_IO_TIMEOUT || event == MR_IO_INTERRUPTED) {
            continue;
        }
        if (event != MR_IO_DATA) {
            return MR_ERR_IO;
        }

        serve_client(server, client_fd);
        mr_socket_close(client_fd);
    }

    mr_log(MR_LOG_INFO, "encerrando");
    return MR_OK;
}

void mr_server_destroy(mr_server *server)
{
    if (server == NULL) {
        return;
    }
    if (server->listening) {
        mr_socket_close(server->listen_fd);
        server->listen_fd = -1;
        server->listening = 0;
    }
    server->db = NULL;
}
