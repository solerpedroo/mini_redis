#define _GNU_SOURCE

#include "network/network.h"

#include "common/log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

/* O accept acorda cerca de uma vez por segundo para observar o pedido de parada. */
#define MR_ACCEPT_TIMEOUT_MS 1000

static int set_reuseaddr(int fd)
{
    int yes = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) != 0) {
        return -1;
    }
    return 0;
}

static void set_nodelay(int fd)
{
    int yes = 1;
    /* Falha aqui só atrasa pacotes pequenos. A conexão continua válida. */
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
}

static int apply_timeout(int fd, int which, int timeout_ms)
{
    struct timeval tv;

    if (timeout_ms < 0) {
        return 0;
    }
    tv.tv_sec = (time_t)(timeout_ms / 1000);
    tv.tv_usec = (suseconds_t)((timeout_ms % 1000) * 1000);
    if (setsockopt(fd, SOL_SOCKET, which, &tv, sizeof tv) != 0) {
        return -1;
    }
    return 0;
}

mr_status mr_socket_set_timeouts(int fd, int recv_ms, int send_ms)
{
    if (fd < 0) {
        return MR_ERR_INVALID;
    }
    if (apply_timeout(fd, SO_RCVTIMEO, recv_ms) != 0) {
        return MR_ERR_IO;
    }
    if (apply_timeout(fd, SO_SNDTIMEO, send_ms) != 0) {
        return MR_ERR_IO;
    }
    return MR_OK;
}

static mr_status open_ipv4(const char *address, uint16_t port, int allow_public,
                           struct sockaddr_in *addr, int *fd_out)
{
    int fd;

    if (address == NULL || addr == NULL || fd_out == NULL || port == 0) {
        return MR_ERR_INVALID;
    }
    *fd_out = -1;
    memset(addr, 0, sizeof(*addr));
    addr->sin_family = AF_INET;
    addr->sin_port = htons(port);
    if (inet_pton(AF_INET, address, &addr->sin_addr) != 1) {
        mr_log(MR_LOG_ERROR, "endereco IPv4 invalido: %s", address);
        return MR_ERR_INVALID;
    }
    if (addr->sin_addr.s_addr == htonl(INADDR_ANY) && !allow_public) {
        mr_log(MR_LOG_ERROR, "recusando 0.0.0.0; passe --public para escutar em todas as interfaces");
        return MR_ERR_INVALID;
    }

    fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        mr_log(MR_LOG_ERROR, "socket: %s", strerror(errno));
        return MR_ERR_IO;
    }
    *fd_out = fd;
    return MR_OK;
}

mr_status mr_tcp_listen(const char *address, uint16_t port, int allow_public, int *listen_fd)
{
    struct sockaddr_in addr;
    int fd = -1;
    mr_status status;

    if (listen_fd == NULL) {
        return MR_ERR_INVALID;
    }
    *listen_fd = -1;
    status = open_ipv4(address, port, allow_public, &addr, &fd);
    if (status != MR_OK) {
        return status;
    }
    if (set_reuseaddr(fd) != 0 ||
        bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        listen(fd, 128) != 0 ||
        mr_socket_set_timeouts(fd, MR_ACCEPT_TIMEOUT_MS, -1) != MR_OK) {
        mr_log(MR_LOG_ERROR, "listen em %s:%u: %s", address, (unsigned)port, strerror(errno));
        mr_socket_close(fd);
        return MR_ERR_IO;
    }
    *listen_fd = fd;
    return MR_OK;
}

mr_io_event mr_tcp_accept(int listen_fd, int *client_fd)
{
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof peer;
    int fd;

    if (client_fd == NULL) {
        return MR_IO_ERROR;
    }
    *client_fd = -1;
    fd = accept(listen_fd, (struct sockaddr *)&peer, &peer_len);
    if (fd < 0) {
        if (errno == EINTR) {
            return MR_IO_INTERRUPTED;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) {
            return MR_IO_TIMEOUT;
        }
        mr_log(MR_LOG_ERROR, "accept: %s", strerror(errno));
        return MR_IO_ERROR;
    }
    set_nodelay(fd);
    *client_fd = fd;
    return MR_IO_DATA;
}

mr_status mr_tcp_connect(const char *address, uint16_t port, int *client_fd)
{
    struct sockaddr_in addr;
    int fd = -1;
    mr_status status;

    if (client_fd == NULL) {
        return MR_ERR_INVALID;
    }
    *client_fd = -1;
    /* Cliente também não sai para 0.0.0.0 por engano. */
    status = open_ipv4(address, port, 0, &addr, &fd);
    if (status != MR_OK) {
        return status;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        mr_log(MR_LOG_ERROR, "connect em %s:%u: %s", address, (unsigned)port, strerror(errno));
        mr_socket_close(fd);
        return MR_ERR_IO;
    }
    set_nodelay(fd);
    *client_fd = fd;
    return MR_OK;
}

mr_status mr_socket_send_all(int fd, const void *data, size_t len)
{
    const unsigned char *cursor = data;
    size_t left = len;

    if (fd < 0 || (data == NULL && len > 0)) {
        return MR_ERR_INVALID;
    }
    while (left > 0) {
        ssize_t n = send(fd, cursor, left, MSG_NOSIGNAL);
        size_t sent;

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return MR_ERR_IO;
        }
        if (n == 0) {
            return MR_ERR_IO;
        }
        sent = (size_t)n;
        cursor += sent;
        left -= sent;
    }
    return MR_OK;
}

mr_io_event mr_socket_recv(int fd, void *buf, size_t cap, size_t *nread)
{
    ssize_t n;

    if (nread != NULL) {
        *nread = 0;
    }
    if (fd < 0 || buf == NULL || cap == 0 || nread == NULL) {
        return MR_IO_ERROR;
    }
    n = recv(fd, buf, cap, 0);
    if (n == 0) {
        return MR_IO_CLOSED;
    }
    if (n > 0) {
        *nread = (size_t)n;
        return MR_IO_DATA;
    }
    if (errno == EINTR) {
        return MR_IO_INTERRUPTED;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) {
        return MR_IO_TIMEOUT;
    }
    return MR_IO_ERROR;
}

void mr_socket_close(int fd)
{
    if (fd >= 0) {
        (void)close(fd);
    }
}
