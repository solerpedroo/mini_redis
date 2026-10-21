#include "core/hashtable.h"

#include "common/alloc.h"

#include <stdbool.h>
#include <string.h>

/* O byte extra no fim da chave é só para depuração. A busca usa key_length. */

/* FNV-1a 64-bit. Constantes públicas do algoritmo (não são segredo). */
#define FNV1A_OFFSET 14695981039346656037ULL
#define FNV1A_PRIME 1099511628211ULL

uint64_t mr_hash_fnv1a(const void *data, size_t len)
{
    const unsigned char *bytes = data;
    uint64_t hash = FNV1A_OFFSET;
    size_t i;

    if (bytes == NULL && len > 0) {
        return 0;
    }

    for (i = 0; i < len; i++) {
        hash ^= (uint64_t)bytes[i];
        hash *= FNV1A_PRIME;
    }
    return hash;
}

static size_t bucket_index(const mr_hash_table *ht, const char *key, size_t key_len)
{
    uint64_t hash = mr_hash_fnv1a(key, key_len);
    return (size_t)(hash % (uint64_t)ht->bucket_count);
}

static bool keys_equal(const mr_entry *entry, const char *key, size_t key_len)
{
    if (entry->key_length != key_len) {
        return false;
    }
    if (key_len == 0) {
        return true;
    }
    return memcmp(entry->key, key, key_len) == 0;
}

/*
 * Acha a entrada e, se prev_out não for NULL, também o nó anterior.
 * prev_out fica NULL quando a chave está na cabeça do bucket.
 */
static mr_entry *find_in_bucket(mr_entry *head, const char *key, size_t key_len,
                                mr_entry **prev_out)
{
    mr_entry *prev = NULL;
    mr_entry *cur = head;

    while (cur != NULL) {
        if (keys_equal(cur, key, key_len)) {
            if (prev_out != NULL) {
                *prev_out = prev;
            }
            return cur;
        }
        prev = cur;
        cur = cur->bucket_next;
    }

    if (prev_out != NULL) {
        *prev_out = NULL;
    }
    return NULL;
}

static bool table_ready(const mr_hash_table *ht)
{
    return ht != NULL && ht->buckets != NULL && ht->bucket_count > 0;
}

/*
 * A próxima chave nova deixaria count/buckets > 0.75?
 * Comparação inteira: (count + 1) * 4 > buckets * 3.
 * Igual a 0.75 ainda não cresce; só passa disso.
 */
static bool needs_grow(const mr_hash_table *ht)
{
    size_t next;

    if (ht->count == SIZE_MAX) {
        return true;
    }
    next = ht->count + 1;

    /* Evita overflow nas duas multiplicações antes de comparar. */
    if (next > SIZE_MAX / 4 || ht->bucket_count > SIZE_MAX / 3) {
        return true;
    }
    return (next * 4) > (ht->bucket_count * 3);
}

/*
 * Dobra a quantidade de buckets e redistribui os nós já existentes.
 * Não copia chave nem entrada: só muda os ponteiros bucket_next.
 * Se o calloc falhar, a tabela antiga permanece intacta.
 */
static mr_status rehash(mr_hash_table *ht)
{
    mr_entry **new_buckets;
    size_t new_count;
    size_t i;

    if (ht->bucket_count > SIZE_MAX / 2) {
        return MR_ERR_LIMIT;
    }
    new_count = ht->bucket_count * 2;

    new_buckets = mr_calloc(new_count, sizeof(*new_buckets));
    if (new_buckets == NULL) {
        return MR_ERR_NOMEM;
    }

    for (i = 0; i < ht->bucket_count; i++) {
        mr_entry *cur = ht->buckets[i];
        while (cur != NULL) {
            mr_entry *next = cur->bucket_next;
            size_t idx = (size_t)(mr_hash_fnv1a(cur->key, cur->key_length) %
                                  (uint64_t)new_count);
            cur->bucket_next = new_buckets[idx];
            new_buckets[idx] = cur;
            cur = next;
        }
    }

    mr_free(ht->buckets);
    ht->buckets = new_buckets;
    ht->bucket_count = new_count;
    return MR_OK;
}

mr_entry *mr_entry_create(const char *key, size_t key_len)
{
    mr_entry *entry;

    if (key == NULL || key_len == SIZE_MAX) {
        return NULL;
    }

    entry = mr_calloc(1, sizeof(*entry));
    if (entry == NULL) {
        return NULL;
    }

    /* +1 para o '\0' de depuração. key_len == SIZE_MAX já foi recusado. */
    entry->key = mr_malloc(key_len + 1);
    if (entry->key == NULL) {
        mr_free(entry);
        return NULL;
    }

    if (key_len > 0) {
        memcpy(entry->key, key, key_len);
    }
    entry->key[key_len] = '\0';
    entry->key_length = key_len;
    entry->expires_at_ms = -1;
    entry->bucket_next = NULL;
    entry->lru_prev = NULL;
    entry->lru_next = NULL;
    return entry;
}

static void lru_unlink(mr_hash_table *ht, mr_entry *entry)
{
    if (entry->lru_prev != NULL) {
        entry->lru_prev->lru_next = entry->lru_next;
    } else if (ht->lru_head == entry) {
        ht->lru_head = entry->lru_next;
    }
    if (entry->lru_next != NULL) {
        entry->lru_next->lru_prev = entry->lru_prev;
    } else if (ht->lru_tail == entry) {
        ht->lru_tail = entry->lru_prev;
    }
    entry->lru_prev = NULL;
    entry->lru_next = NULL;
}

static void lru_push_mru(mr_hash_table *ht, mr_entry *entry)
{
    entry->lru_prev = ht->lru_tail;
    entry->lru_next = NULL;
    if (ht->lru_tail != NULL) {
        ht->lru_tail->lru_next = entry;
    } else {
        ht->lru_head = entry;
    }
    ht->lru_tail = entry;
}

void mr_ht_lru_touch(mr_hash_table *ht, mr_entry *entry)
{
    if (!table_ready(ht) || entry == NULL || ht->lru_tail == entry) {
        return;
    }
    lru_unlink(ht, entry);
    lru_push_mru(ht, entry);
}

void mr_entry_free(mr_entry *entry)
{
    if (entry == NULL) {
        return;
    }
    mr_value_destroy(&entry->value);
    mr_free(entry->key);
    entry->key = NULL;
    entry->bucket_next = NULL;
    mr_free(entry);
}

mr_status mr_ht_init(mr_hash_table *ht, size_t initial_buckets)
{
    mr_entry **buckets;

    if (ht == NULL) {
        return MR_ERR_INVALID;
    }
    if (ht->buckets != NULL) {
        return MR_ERR_INVALID;
    }
    if (initial_buckets == 0) {
        initial_buckets = MR_HT_DEFAULT_BUCKETS;
    }

    buckets = mr_calloc(initial_buckets, sizeof(*buckets));
    if (buckets == NULL) {
        return MR_ERR_NOMEM;
    }

    ht->buckets = buckets;
    ht->bucket_count = initial_buckets;
    ht->count = 0;
    ht->lru_head = NULL;
    ht->lru_tail = NULL;
    return MR_OK;
}

void mr_ht_destroy(mr_hash_table *ht)
{
    size_t i;

    if (!table_ready(ht)) {
        return;
    }

    for (i = 0; i < ht->bucket_count; i++) {
        mr_entry *cur = ht->buckets[i];
        while (cur != NULL) {
            mr_entry *next = cur->bucket_next;
            mr_entry_free(cur);
            cur = next;
        }
        ht->buckets[i] = NULL;
    }

    mr_free(ht->buckets);
    ht->buckets = NULL;
    ht->bucket_count = 0;
    ht->count = 0;
    ht->lru_head = NULL;
    ht->lru_tail = NULL;
}

mr_entry *mr_ht_find(mr_hash_table *ht, const char *key, size_t key_len)
{
    size_t idx;

    if (!table_ready(ht) || (key == NULL && key_len > 0)) {
        return NULL;
    }
    if (key == NULL) {
        key = "";
    }

    idx = bucket_index(ht, key, key_len);
    return find_in_bucket(ht->buckets[idx], key, key_len, NULL);
}

mr_status mr_ht_insert(mr_hash_table *ht, mr_entry *owned_entry)
{
    mr_entry *existing;
    mr_entry *prev = NULL;
    mr_entry *found;
    size_t idx;

    if (!table_ready(ht) || owned_entry == NULL || owned_entry->key == NULL) {
        return MR_ERR_INVALID;
    }

    existing = mr_ht_find(ht, owned_entry->key, owned_entry->key_length);

    /*
     * Inserir de novo a mesma entrada é no-op. Substituir exigiria liberar
     * a entrada que o chamador ainda acha que está entregando.
     */
    if (existing == owned_entry) {
        return MR_OK;
    }

    /*
     * Cresce antes de mexer na lista. Se o rehash falhar, a chave antiga
     * (se houver) e a entrada nova continuam como estavam.
     * Atualização não aumenta count, então não dispara rehash.
     */
    if (existing == NULL && needs_grow(ht)) {
        mr_status status = rehash(ht);
        if (status != MR_OK) {
            return status;
        }
    }

    idx = bucket_index(ht, owned_entry->key, owned_entry->key_length);

    if (existing != NULL) {
        found = find_in_bucket(ht->buckets[idx], owned_entry->key,
                               owned_entry->key_length, &prev);
        if (found == NULL) {
            /* A busca achou a chave e o rehash não roda em atualização. */
            return MR_ERR_CORRUPT;
        }
        if (prev != NULL) {
            prev->bucket_next = found->bucket_next;
        } else {
            ht->buckets[idx] = found->bucket_next;
        }
        found->bucket_next = NULL;
        lru_unlink(ht, found);
        mr_entry_free(found);
    }

    owned_entry->bucket_next = ht->buckets[idx];
    lru_push_mru(ht, owned_entry);
    ht->buckets[idx] = owned_entry;
    if (existing == NULL) {
        ht->count++;
    }
    return MR_OK;
}

mr_entry *mr_ht_remove(mr_hash_table *ht, const char *key, size_t key_len)
{
    mr_entry *prev = NULL;
    mr_entry *found;
    size_t idx;

    if (!table_ready(ht) || (key == NULL && key_len > 0)) {
        return NULL;
    }
    if (key == NULL) {
        key = "";
    }

    idx = bucket_index(ht, key, key_len);
    found = find_in_bucket(ht->buckets[idx], key, key_len, &prev);
    if (found == NULL) {
        return NULL;
    }

    if (prev != NULL) {
        prev->bucket_next = found->bucket_next;
    } else {
        ht->buckets[idx] = found->bucket_next;
    }
    found->bucket_next = NULL;
    lru_unlink(ht, found);

    if (ht->count > 0) {
        ht->count--;
    }
    return found;
}

size_t mr_ht_count(const mr_hash_table *ht)
{
    if (ht == NULL) {
        return 0;
    }
    return ht->count;
}

size_t mr_ht_bucket_count(const mr_hash_table *ht)
{
    if (ht == NULL) {
        return 0;
    }
    return ht->bucket_count;
}

size_t mr_ht_bucket_length(const mr_hash_table *ht, size_t bucket_index_arg)
{
    mr_entry *cur;
    size_t length = 0;

    if (!table_ready(ht) || bucket_index_arg >= ht->bucket_count) {
        return 0;
    }

    cur = ht->buckets[bucket_index_arg];
    while (cur != NULL) {
        length++;
        cur = cur->bucket_next;
    }
    return length;
}
