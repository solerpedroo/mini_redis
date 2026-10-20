#ifndef MR_SERVER_H
#define MR_SERVER_H

/*
 * Servidor TCP sequencial: aceita um cliente, atende a sessão inteira e só
 * então aceita o próximo. O pool de threads fica para a fase 4.
 *
 * A rede não segura estado do datastore entre comandos. Cada linha é copiada
 * pelo parser; o buffer de leitura não é guardado depois do comando.
 *
 * mr_server_request_stop só escreve um sig_atomic_t. O handler de SIGINT e
 * SIGTERM pode chamá-lo. O resto do encerramento acontece no laço principal,
 * fora do handler. Há um único servidor por processo nesta fase.
 *
 * server e o datastore precisam estar zerados. O servidor não é dono do
 * datastore: quem criou destrói, depois de mr_server_destroy.
 */

#include "common/status.h"
#include "core/datastore.h"

#include <stddef.h>
#include <stdint.h>

typedef struct mr_server_config {
    const char *bind_address; /* NULL vira 127.0.0.1 */
    uint16_t port;            /* 0 é inválido; o padrão prático é 6379 */
    size_t max_clients;       /* guardado para a fase 4; 0 vira 128 */
    size_t worker_threads;    /* >1 é aceito, mas esta fase atende um por vez */
    size_t max_line_bytes;    /* 0 vira o teto do parser (1 MiB + 4 KiB) */
    int allow_public;         /* precisa ser verdadeiro para bind em 0.0.0.0 */
} mr_server_config;

typedef struct mr_server {
    mr_datastore *db;
    int listen_fd;
    int listening;
    char bind_address[64];
    uint16_t port;
    size_t max_line_bytes;
    size_t max_clients;
    size_t worker_threads;
} mr_server;

mr_status mr_server_init(mr_server *server, const mr_server_config *cfg, mr_datastore *db);
mr_status mr_server_run(mr_server *server);
void mr_server_request_stop(mr_server *server);
void mr_server_destroy(mr_server *server);

#endif
