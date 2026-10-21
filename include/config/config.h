#ifndef MR_CONFIG_H
#define MR_CONFIG_H

/*
 * Arquivo texto chave=valor. Linha vazia e comentário (#) são ignorados.
 * Chave desconhecida ou valor inválido recusa o arquivo inteiro e não
 * altera cfg. A mesma chave repetida fica com o último valor.
 *
 * O diretório pai do snapshot só é criado quando há um caminho. Um único
 * nível: ./data/dump.mrdb cria ./data. Não cria uma árvore.
 */

#include "common/status.h"
#include "core/datastore.h"

#include <stddef.h>
#include <stdint.h>

#define MR_CONFIG_BIND_MAX 64u
#define MR_CONFIG_PATH_MAX 512u

typedef struct mr_file_config {
    char bind_address[MR_CONFIG_BIND_MAX];
    uint16_t port;
    size_t max_clients;
    size_t worker_threads;
    size_t max_line_bytes; /* 0 pede o teto padrão do servidor */
    size_t max_memory_bytes;
    mr_evict_policy eviction;
    char snapshot_path[MR_CONFIG_PATH_MAX];
    int has_snapshot_path;
    int load_snapshot;
} mr_file_config;

void mr_config_set_defaults(mr_file_config *cfg);

/* Arquivo ausente: MR_ERR_NOT_FOUND e cfg intacto. */
mr_status mr_config_load(mr_file_config *cfg, const char *path);

/* Sem barra no caminho, não cria nada. EEXIST é sucesso. */
mr_status mr_config_ensure_snapshot_dir(const char *path);

#endif
