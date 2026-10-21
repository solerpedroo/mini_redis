#ifndef MR_DATASTORE_H
#define MR_DATASTORE_H

/*
 * Armazenamento em memória de chaves string, com TTL e LRU.
 *
 * Chave: 1 a 256 bytes, sem '\0' no meio. Valor: 0 a 1 MiB.
 * SET substitui o valor e apaga o TTL anterior.
 *
 * O prazo em execução usa o relógio monotônico (CLOCK_MONOTONIC), em
 * milissegundos. Uma mudança do relógio de parede não encurta nem estica
 * o TTL. O snapshot converte esse prazo para horário UTC ao gravar.
 *
 * Chave expirada é tratada como ausente: GET, EXISTS, DEL, TTL, EXPIRE e
 * PERSIST não a enxergam, e a entrada é liberada na hora (expiração lazy).
 * Cada operação também varre um pedaço da tabela e apaga outras expiradas.
 *
 * max_memory_bytes == 0 desliga o teto. O teto conta a soma dos tamanhos
 * de chaves e valores, não o RSS. sizeof(entrada) e os buckets entram só
 * na estimativa de mr_store_stats. Se a chave nova, sozinha, for maior que
 * o teto, a escrita devolve MR_ERR_LIMIT e não apaga nada.
 *
 * noeviction (padrão) recusa a escrita que não cabe.
 * allkeys-lru libera as chaves menos usadas até caber, sem remover a chave
 * que está sendo atualizada. GET e EXISTS de chave viva sobem a chave para
 * o fim da lista (mais recente).
 *
 * db precisa estar zerado antes do init. get_copy entrega uma cópia que o
 * chamador libera com mr_bytes_free.
 *
 * As funções públicas pegam um único mutex. Ele cobre a tabela, o TTL e a
 * LRU, e não é solto no meio da operação. A rede não segura esse mutex
 * durante recv/send. mr_store_destroy só é seguro quando nenhum outro
 * thread usa o banco.
 *
 * mr_store_set_now_fn troca o relógio para os testes. NULL volta ao
 * CLOCK_MONOTONIC. Não chame isso com threads já dentro do banco.
 */

#include "common/bytes.h"
#include "common/status.h"
#include "core/hashtable.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MR_STORE_KEY_MAX 256u
#define MR_STORE_VALUE_MAX (1u << 20)
/* KEYS * recusa acima disto e não devolve lista parcial. */
#define MR_STORE_KEYS_MAX 10000u

typedef enum mr_evict_policy {
    MR_EVICT_NOEVICTION = 0,
    MR_EVICT_ALLKEYS_LRU = 1
} mr_evict_policy;

typedef struct mr_datastore {
    mr_hash_table table;
    size_t max_memory_bytes;
    size_t used_bytes; /* soma key_length + value_length das chaves vivas */
    mr_evict_policy policy;
    size_t scan_bucket;
    uint64_t expired_keys;
    uint64_t evicted_keys;
    uint64_t commands; /* linhas aceitas pelo executor */
    uint64_t hits;     /* GET de string viva */
    uint64_t misses;   /* GET de chave ausente ou expirada */
    pthread_mutex_t lock;
    int lock_ready; /* 1 depois do pthread_mutex_init */
} mr_datastore;

typedef struct mr_store_stats {
    size_t keys;
    size_t used_bytes;
    size_t max_memory_bytes;
    size_t estimate_bytes; /* payload + entradas + vetor de buckets */
    uint64_t expired_keys;
    uint64_t evicted_keys;
    uint64_t commands;
    uint64_t hits;
    uint64_t misses;
    mr_evict_policy policy;
} mr_store_stats;

mr_status mr_store_init(mr_datastore *db, size_t max_memory_bytes);
void mr_store_destroy(mr_datastore *db);

mr_status mr_store_set_policy(mr_datastore *db, mr_evict_policy policy);
void mr_store_set_now_fn(int64_t (*now_ms)(void));

mr_status mr_store_set(mr_datastore *db, const char *key, size_t key_len,
                       const void *value, size_t value_len);
mr_status mr_store_get_copy(mr_datastore *db, const char *key, size_t key_len,
                            mr_bytes *out);
mr_status mr_store_del(mr_datastore *db, const char *key, size_t key_len,
                       bool *was_removed);
mr_status mr_store_exists(mr_datastore *db, const char *key, size_t key_len,
                          bool *exists);

/*
 * Soma delta num inteiro. Chave ausente nasce como inteiro 0 e recebe delta.
 * String e lista devolvem MR_ERR_TYPE e não mudam. Estouro de int64 devolve
 * MR_ERR_LIMIT e deixa o valor como estava. O TTL não é apagado.
 */
mr_status mr_store_add(mr_datastore *db, const char *key, size_t key_len,
                       int64_t delta, int64_t *result);

/* to_left insere na cabeça. new_len é o tamanho da lista depois da inserção. */
mr_status mr_store_list_push(mr_datastore *db, const char *key, size_t key_len,
                             bool to_left, const void *elem, size_t elem_len,
                             size_t *new_len);

/* had=false se a chave não existe ou a lista está vazia. out é cópia do chamador. */
mr_status mr_store_list_pop(mr_datastore *db, const char *key, size_t key_len,
                            bool from_left, mr_bytes *out, bool *had);

/*
 * Chave ausente devolve count 0. Índice negativo conta da cauda.
 * *items é um vetor de cópias; o chamador libera cada uma e o vetor.
 */
mr_status mr_store_list_range(mr_datastore *db, const char *key, size_t key_len,
                              int64_t start, int64_t stop, mr_bytes **items,
                              size_t *count);

/*
 * ttl_seconds <= 0 apaga a chave na hora e devolve applied=true se ela
 * existia. Segundos positivos gravam o prazo. Chave ausente: applied=false.
 */
mr_status mr_store_expire(mr_datastore *db, const char *key, size_t key_len,
                          int64_t ttl_seconds, bool *applied);

/*
 * -2 ausente ou já expirada, -1 sem prazo, ou segundos restantes
 * arredondados para baixo. Menos de 1 segundo ainda vivo vira 0.
 */
mr_status mr_store_ttl(mr_datastore *db, const char *key, size_t key_len,
                       int64_t *ttl_seconds);

/* cleared=true só quando havia um prazo e ele foi removido. */
mr_status mr_store_persist(mr_datastore *db, const char *key, size_t key_len,
                           bool *cleared);

mr_status mr_store_get_stats(mr_datastore *db, mr_store_stats *out);

/* Apaga as expiradas que ainda estavam na tabela e devolve só as vivas. */
mr_status mr_store_dbsize(mr_datastore *db, size_t *count);

/*
 * Copia as chaves vivas. A ordem é a dos buckets, não alfabética.
 * *keys pertence ao chamador: liberar cada mr_bytes e depois o vetor com mr_free.
 * Mais de MR_STORE_KEYS_MAX devolve MR_ERR_LIMIT e keys NULL.
 */
mr_status mr_store_keys(mr_datastore *db, mr_bytes **keys, size_t *count);

/* Apaga todas as chaves. Contadores de comando, hit e eviction ficam. */
mr_status mr_store_flush(mr_datastore *db);

/* Soma um comando. O executor chama depois de montar a resposta. */
mr_status mr_store_count_command(mr_datastore *db);

#endif
