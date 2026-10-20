#ifndef MR_DATASTORE_H
#define MR_DATASTORE_H

/*
 * Armazenamento em memória de chaves string.
 *
 * Chave: 1 a 256 bytes, sem '\0' no meio. Valor: 0 a 1 MiB.
 * SET substitui o valor anterior. Quando TTL existir (fase 5), o SET também
 * limpa o prazo. Ainda não há expiração nesta fase.
 *
 * max_memory_bytes == 0 desliga o teto. Com teto, a conta é a soma dos
 * tamanhos de chaves e valores (estimativa interna, não é o RSS do processo
 * e ainda não inclui os buckets da tabela). Se a escrita não cabe, a função
 * devolve MR_ERR_LIMIT e o valor antigo permanece.
 *
 * db precisa estar zerado antes do init. get_copy entrega uma cópia que o
 * chamador libera com mr_bytes_free.
 *
 * As funções públicas pegam um único mutex. Ele cobre a tabela inteira e
 * não é solto no meio de um SET/GET/DEL/EXISTS. Quem chama não deve segurar
 * esse mutex: a rede libera o lock antes de voltar a esperar recv/send.
 * mr_store_destroy só é seguro depois que nenhum outro thread usa o banco.
 */

#include "common/bytes.h"
#include "common/status.h"
#include "core/hashtable.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

#define MR_STORE_KEY_MAX 256u
#define MR_STORE_VALUE_MAX (1u << 20)

typedef struct mr_datastore {
    mr_hash_table table;
    size_t max_memory_bytes;
    size_t used_bytes;
    pthread_mutex_t lock;
    int lock_ready; /* 1 depois do pthread_mutex_init */
} mr_datastore;

mr_status mr_store_init(mr_datastore *db, size_t max_memory_bytes);
void mr_store_destroy(mr_datastore *db);

mr_status mr_store_set(mr_datastore *db, const char *key, size_t key_len,
                       const void *value, size_t value_len);
mr_status mr_store_get_copy(mr_datastore *db, const char *key, size_t key_len,
                            mr_bytes *out);
mr_status mr_store_del(mr_datastore *db, const char *key, size_t key_len,
                       bool *was_removed);
mr_status mr_store_exists(mr_datastore *db, const char *key, size_t key_len,
                          bool *exists);

#endif
