#define _GNU_SOURCE

#include "network/server.h"

#include "commands/executor.h"
#include "commands/parser.h"
#include "common/alloc.h"
#include "common/log.h"
#include "network/network.h"

#include <signal.h>
#include <string.h>
#include <sys/socket.h>

#define MR_DEFAULT_WORKERS 4u
#define MR_MAX_WORKERS 64u
#define MR_DEFAULT_CLIENTS 128u
#define MR_MAX_CLIENTS 1024u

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

static void *worker_main(void *arg);

static void queue_stop(mr_server *server)
{
    size_t i;

    if (!server->queue_ready) {
        return;
    }

    pthread_mutex_lock(&server->queue_mu);
    server->queue_closed = 1;
    /* Não começa sessão nova no meio do encerramento. */
    while (server->queue_count > 0) {
        int fd = server->queue_fds[server->queue_head];
        server->queue_head = (server->queue_head + 1) % server->queue_cap;
        server->queue_count--;
        mr_socket_close(fd);
    }
    if (server->active_fds != NULL) {
        for (i = 0; i < server->worker_threads; i++) {
            if (server->active_fds[i] >= 0) {
                /* Acorda o recv do worker sem fechar o fd duas vezes. */
                (void)shutdown(server->active_fds[i], SHUT_RDWR);
            }
        }
    }
    pthread_cond_broadcast(&server->queue_not_empty);
    pthread_cond_broadcast(&server->queue_not_full);
    pthread_mutex_unlock(&server->queue_mu);

    for (i = 0; i < server->worker_count; i++) {
        pthread_join(server->workers[i], NULL);
    }
    server->worker_count = 0;

    pthread_cond_destroy(&server->queue_not_full);
    pthread_cond_destroy(&server->queue_not_empty);
    pthread_mutex_destroy(&server->queue_mu);
    mr_free(server->queue_fds);
    mr_free(server->workers);
    mr_free(server->worker_starts);
    mr_free(server->active_fds);
    server->queue_fds = NULL;
    server->workers = NULL;
    server->worker_starts = NULL;
    server->active_fds = NULL;
    server->queue_ready = 0;
}

static int queue_push(mr_server *server, int fd)
{
    pthread_mutex_lock(&server->queue_mu);
    while (server->queue_count == server->queue_cap && !server->queue_closed && !stop_requested()) {
        pthread_cond_wait(&server->queue_not_full, &server->queue_mu);
    }
    if (server->queue_closed || stop_requested()) {
        pthread_mutex_unlock(&server->queue_mu);
        mr_socket_close(fd);
        return -1;
    }
    server->queue_fds[(server->queue_head + server->queue_count) % server->queue_cap] = fd;
    server->queue_count++;
    pthread_cond_signal(&server->queue_not_empty);
    pthread_mutex_unlock(&server->queue_mu);
    return 0;
}

static int queue_pop(mr_server *server)
{
    int fd;

    pthread_mutex_lock(&server->queue_mu);
    while (server->queue_count == 0 && !server->queue_closed) {
        pthread_cond_wait(&server->queue_not_empty, &server->queue_mu);
    }
    if (server->queue_count == 0) {
        pthread_mutex_unlock(&server->queue_mu);
        return -1;
    }
    fd = server->queue_fds[server->queue_head];
    server->queue_head = (server->queue_head + 1) % server->queue_cap;
    server->queue_count--;
    pthread_cond_signal(&server->queue_not_full);
    pthread_mutex_unlock(&server->queue_mu);
    return fd;
}

static void *worker_main(void *arg)
{
    mr_worker_start *start = arg;
    mr_server *server = start->server;
    size_t index = start->index;

    for (;;) {
        int fd = queue_pop(server);
        if (fd < 0) {
            break;
        }
        pthread_mutex_lock(&server->queue_mu);
        server->active_fds[index] = fd;
        pthread_mutex_unlock(&server->queue_mu);

        serve_client(server, fd);

        pthread_mutex_lock(&server->queue_mu);
        server->active_fds[index] = -1;
        pthread_mutex_unlock(&server->queue_mu);
        mr_socket_close(fd);
    }
    return NULL;
}

static mr_status start_workers(mr_server *server)
{
    size_t i;

    server->queue_fds = mr_calloc(server->max_clients, sizeof(*server->queue_fds));
    server->workers = mr_calloc(server->worker_threads, sizeof(*server->workers));
    server->worker_starts = mr_calloc(server->worker_threads, sizeof(*server->worker_starts));
    server->active_fds = mr_calloc(server->worker_threads, sizeof(*server->active_fds));
    if (server->queue_fds == NULL || server->workers == NULL ||
        server->worker_starts == NULL || server->active_fds == NULL) {
        mr_free(server->queue_fds);
        mr_free(server->workers);
        mr_free(server->worker_starts);
        mr_free(server->active_fds);
        server->queue_fds = NULL;
        server->workers = NULL;
        server->worker_starts = NULL;
        server->active_fds = NULL;
        return MR_ERR_NOMEM;
    }
    for (i = 0; i < server->worker_threads; i++) {
        server->active_fds[i] = -1;
        server->worker_starts[i].server = server;
        server->worker_starts[i].index = i;
    }
    if (pthread_mutex_init(&server->queue_mu, NULL) != 0) {
        mr_free(server->queue_fds);
        mr_free(server->workers);
        mr_free(server->worker_starts);
        mr_free(server->active_fds);
        server->queue_fds = NULL;
        server->workers = NULL;
        server->worker_starts = NULL;
        server->active_fds = NULL;
        return MR_ERR_IO;
    }
    if (pthread_cond_init(&server->queue_not_empty, NULL) != 0) {
        pthread_mutex_destroy(&server->queue_mu);
        mr_free(server->queue_fds);
        mr_free(server->workers);
        mr_free(server->worker_starts);
        mr_free(server->active_fds);
        server->queue_fds = NULL;
        server->workers = NULL;
        server->worker_starts = NULL;
        server->active_fds = NULL;
        return MR_ERR_IO;
    }
    if (pthread_cond_init(&server->queue_not_full, NULL) != 0) {
        pthread_cond_destroy(&server->queue_not_empty);
        pthread_mutex_destroy(&server->queue_mu);
        mr_free(server->queue_fds);
        mr_free(server->workers);
        mr_free(server->worker_starts);
        mr_free(server->active_fds);
        server->queue_fds = NULL;
        server->workers = NULL;
        server->worker_starts = NULL;
        server->active_fds = NULL;
        return MR_ERR_IO;
    }

    server->queue_cap = server->max_clients;
    server->queue_count = 0;
    server->queue_head = 0;
    server->queue_closed = 0;
    server->queue_ready = 1;
    server->worker_count = 0;

    for (i = 0; i < server->worker_threads; i++) {
        if (pthread_create(&server->workers[i], NULL, worker_main, &server->worker_starts[i]) != 0) {
            mr_log(MR_LOG_ERROR, "pthread_create falhou");
            server->worker_count = i;
            queue_stop(server);
            return MR_ERR_IO;
        }
    }
    server->worker_count = server->worker_threads;
    return MR_OK;
}

mr_status mr_server_init(mr_server *server, const mr_server_config *cfg, mr_datastore *db)
{
    const char *address;
    size_t max_line;
    size_t address_len;
    size_t workers;
    size_t clients;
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

    workers = cfg->worker_threads == 0 ? MR_DEFAULT_WORKERS : cfg->worker_threads;
    clients = cfg->max_clients == 0 ? MR_DEFAULT_CLIENTS : cfg->max_clients;
    if (workers > MR_MAX_WORKERS || clients > MR_MAX_CLIENTS) {
        mr_socket_close(fd);
        return MR_ERR_LIMIT;
    }

    memcpy(server->bind_address, address, address_len + 1);
    server->db = db;
    server->listen_fd = fd;
    server->listening = 1;
    server->port = cfg->port;
    server->max_line_bytes = max_line;
    server->max_clients = clients;
    server->worker_threads = workers;
    return MR_OK;
}

mr_status mr_server_run(mr_server *server)
{
    mr_status status = MR_OK;

    if (server == NULL || !server->listening || server->db == NULL) {
        return MR_ERR_INVALID;
    }

    status = start_workers(server);
    if (status != MR_OK) {
        return status;
    }

    mr_log(MR_LOG_INFO, "escutando %s:%u (%zu workers, fila %zu)",
           server->bind_address, (unsigned)server->port,
           server->worker_threads, server->max_clients);
    while (!stop_requested()) {
        int client_fd = -1;
        mr_io_event event = mr_tcp_accept(server->listen_fd, &client_fd);

        if (event == MR_IO_TIMEOUT || event == MR_IO_INTERRUPTED) {
            continue;
        }
        if (event != MR_IO_DATA) {
            status = MR_ERR_IO;
            break;
        }
        if (queue_push(server, client_fd) != 0) {
            break;
        }
    }

    queue_stop(server);
    mr_log(MR_LOG_INFO, "encerrando");
    return status;
}

void mr_server_destroy(mr_server *server)
{
    if (server == NULL) {
        return;
    }
    queue_stop(server);
    if (server->listening) {
        mr_socket_close(server->listen_fd);
        server->listen_fd = -1;
        server->listening = 0;
    }
    server->db = NULL;
}
