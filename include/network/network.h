#ifndef MR_NETWORK_H
#define MR_NETWORK_H

/*
 * Envoltório fino de sockets POSIX. Não conhece o datastore nem o parser.
 *
 * mr_socket_send_all repete send até esvaziar o buffer e usa MSG_NOSIGNAL,
 * então um cliente que fecha a conexão não mata o processo com SIGPIPE.
 * EINTR é tentado de novo. Timeout (EAGAIN / EWOULDBLOCK / ETIMEDOUT) é erro.
 *
 * mr_socket_recv devolve um evento, porque recv == 0 (peer fechou), timeout
 * e interrupção por sinal não são a mesma coisa.
 */

#include "common/status.h"

#include <stddef.h>
#include <stdint.h>

typedef enum mr_io_event {
    MR_IO_DATA = 0,
    MR_IO_CLOSED,
    MR_IO_TIMEOUT,
    MR_IO_INTERRUPTED,
    MR_IO_ERROR
} mr_io_event;

/*
 * Abre um socket de escuta IPv4. port 0 é recusado.
 * 0.0.0.0 só é aceito com allow_public != 0: este servidor é educacional.
 * Em sucesso *listen_fd pertence ao chamador, que fecha com mr_socket_close.
 */
mr_status mr_tcp_listen(const char *address, uint16_t port, int allow_public, int *listen_fd);

/* Aceita um cliente. O fd de escuta deve ter timeout para o laço poder parar. */
mr_io_event mr_tcp_accept(int listen_fd, int *client_fd);

mr_status mr_tcp_connect(const char *address, uint16_t port, int *client_fd);

/* recv_ms ou send_ms < 0 não altera aquele lado. 0 deixa o socket bloqueante. */
mr_status mr_socket_set_timeouts(int fd, int recv_ms, int send_ms);

mr_status mr_socket_send_all(int fd, const void *data, size_t len);
mr_io_event mr_socket_recv(int fd, void *buf, size_t cap, size_t *nread);
void mr_socket_close(int fd);

#endif
