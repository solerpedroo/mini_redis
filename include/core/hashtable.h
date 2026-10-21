#ifndef MR_HASHTABLE_H
#define MR_HASHTABLE_H

/*
 * Tabela hash com encadeamento separado (separate chaining).
 *
 * Complexidade esperada de insert/find/remove: O(1).
 * Pior caso: O(n), quando todas as chaves caem no mesmo bucket.
 * Rehash (dobrar os buckets): O(n), disparado quando a próxima inserção
 * deixaria count/buckets acima de 0.75.
 *
 * O hash é FNV-1a 64-bit. Ele é fácil de explicar e não é criptográfico:
 * não protege contra colisões montadas de propósito. Por isso o servidor
 * futuro escuta em 127.0.0.1, não em uma rede aberta.
 *
 * Propriedade de memória:
 *   - mr_entry_create devolve uma entrada que pertence ao chamador.
 *   - mr_ht_insert toma essa posse só quando retorna MR_OK.
 *     Em qualquer erro a entrada continua com o chamador, que chama
 *     mr_entry_free.
 *   - mr_ht_find devolve um ponteiro emprestado. Ele vale até o próximo
 *     insert, remove ou destroy.
 *   - mr_ht_remove devolve a entrada ao chamador (ou NULL se não achou).
 *   - mr_ht_destroy libera todas as entradas que ainda estão na tabela.
 *
 * A tabela ainda não é thread-safe. O mutex único fica no datastore.
 *
 * Cada entrada tem prazo (expires_at_ms, -1 sem TTL) e elos de LRU.
 * A lista é duplamente encadeada: lru_head é a menos recente, lru_tail a
 * mais recente. Inserir coloca no fim; remover tira da lista em O(1).
 * O rehash só troca bucket_next e não mexe nessa ordem.
 * Quem decide expiração e eviction é o datastore.
 * mr_entry_free libera a chave e o valor.
 */

#include "common/status.h"
#include "core/value.h"

#include <stddef.h>
#include <stdint.h>

/*
 * O layout fica no header porque mr_ht_init preenche uma struct do chamador
 * (pode viver na stack). Fora de src/core/hashtable.c, trate os campos como
 * somente leitura: chave, valor e encadeamento são mantidos pelas funções.
 */
typedef struct mr_entry {
    char *key;
    size_t key_length;
    mr_value value;
    int64_t expires_at_ms; /* -1 sem prazo; milissegundos do relógio monotônico */
    struct mr_entry *bucket_next;
    struct mr_entry *lru_prev;
    struct mr_entry *lru_next;
} mr_entry;

typedef struct mr_hash_table {
    mr_entry **buckets; /* cada posição é a cabeça de uma lista de colisões */
    size_t bucket_count;
    size_t count;       /* chaves armazenadas, não o número de buckets */
    mr_entry *lru_head; /* menos recentemente usada */
    mr_entry *lru_tail; /* mais recentemente usada */
} mr_hash_table;

/* Número de buckets usado quando mr_ht_init recebe 0. */
#define MR_HT_DEFAULT_BUCKETS 64u

uint64_t mr_hash_fnv1a(const void *data, size_t len);

/*
 * Copia key_len bytes. A chave pode conter '\0' no meio; a comparação usa
 * o tamanho, não strlen. key NULL é recusado. Chave vazia (len 0) é válida.
 * Em falha devolve NULL e não vaza memória.
 */
mr_entry *mr_entry_create(const char *key, size_t key_len);
void mr_entry_free(mr_entry *entry);

/*
 * ht precisa estar zerada (mr_hash_table ht = {0}) ou já destruída.
 * initial_buckets == 0 escolhe MR_HT_DEFAULT_BUCKETS.
 * Chamada repetida sem destroy devolve MR_ERR_INVALID e não vaza a tabela antiga.
 */
mr_status mr_ht_init(mr_hash_table *ht, size_t initial_buckets);
void mr_ht_destroy(mr_hash_table *ht);

mr_entry *mr_ht_find(mr_hash_table *ht, const char *key, size_t key_len);

/*
 * Insere owned_entry. Se a chave já existe, a entrada antiga é liberada e a
 * nova ocupa o lugar (atualização). O count não muda nesse caso.
 * Em erro, owned_entry não é liberada e a tabela fica como estava.
 */
mr_status mr_ht_insert(mr_hash_table *ht, mr_entry *owned_entry);

mr_entry *mr_ht_remove(mr_hash_table *ht, const char *key, size_t key_len);

/* Move a entrada para o fim da LRU (acesso bem-sucedido). O(1). */
void mr_ht_lru_touch(mr_hash_table *ht, mr_entry *entry);

size_t mr_ht_count(const mr_hash_table *ht);
size_t mr_ht_bucket_count(const mr_hash_table *ht);

/* Quantos nós estão neste bucket. 0 se o índice não existe. Útil para testes. */
size_t mr_ht_bucket_length(const mr_hash_table *ht, size_t bucket_index);

#endif
