#ifndef MR_SERVER_H
#define MR_SERVER_H

/*
 * Servidor com um pool fixo de workers. A thread principal só aceita sockets
 * e os coloca numa fila limitada. Cada worker tira um cliente e atende a
 * sessão inteira. Não nasce uma thread por conexão.
 *
 * Conexão ociosa ocupa um worker até o timeout de leitura (30 s). Por isso
 * a fila e o número de workers são fixos: um cliente parado não esgota o
 * processo, só atrasa quem está atrás dele naquele worker.
 *
 * O mutex do datastore fica dentro de SET/GET/DEL/EXISTS. recv e send
 * acontecem fora dele. A fila tem o próprio mutex; ninguém pega o mutex do
 * banco segurando o da fila.
 *
 * mr_server_request_stop só escreve um sig_atomic_t. O handler de SIGINT e
 * SIGTERM pode chamá-lo. mr_server_run junta os workers antes de voltar, e
 * só então o chamador pode destruir o datastore.
 *
 * server e o datastore precisam estar zerados. O servidor não é dono do
 * datastore.
 */

#include "common/status.h"
#include "core/datastore.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

typedef struct mr_server mr_server;

/* Argumento de cada worker. Vive até o join, para o encerramento achar o socket. */
typedef struct mr_worker_start {
    mr_server *server;
    size_t index;
} mr_worker_start;

typedef struct mr_server_config {
    const char *bind_address; /* NULL vira 127.0.0.1 */
    uint16_t port;            /* 0 é inválido; o padrão prático é 6379 */
    size_t max_clients;       /* tamanho da fila; 0 vira 128, teto 1024 */
    size_t worker_threads;    /* 0 vira 4, teto 64 */
    size_t max_line_bytes;    /* 0 vira o teto do parser (1 MiB + 4 KiB) */
    int allow_public;         /* precisa ser verdadeiro para bind em 0.0.0.0 */
} mr_server_config;

struct mr_server {
    mr_datastore *db;
    int listen_fd;
    int listening;
    char bind_address[64];
    uint16_t port;
    size_t max_line_bytes;
    size_t max_clients;
    size_t worker_threads;
    int *queue_fds;
    size_t queue_cap;
    size_t queue_count;
    size_t queue_head;
    int queue_closed;
    int queue_ready;
    pthread_mutex_t queue_mu;
    pthread_cond_t queue_not_empty;
    pthread_cond_t queue_not_full;
    pthread_t *workers;
    mr_worker_start *worker_starts;
    int *active_fds;
    size_t worker_count;
};

mr_status mr_server_init(mr_server *server, const mr_server_config *cfg, mr_datastore *db);
mr_status mr_server_run(mr_server *server);
void mr_server_request_stop(mr_server *server);
void mr_server_destroy(mr_server *server);

#endif
