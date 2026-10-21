#define _POSIX_C_SOURCE 200809L

#include "core/datastore.h"

#include "common/alloc.h"
#include "core/value.h"

#include <pthread.h>
#include <string.h>
#include <time.h>

/* Quantas entradas a limpeza ativa olha por operação. */
#define MR_EXPIRE_SCAN_BUDGET 16u

static int64_t (*g_now_fn)(void) = NULL;

/* O mutex padrão não é recursivo: estas funções não podem chamar a API pública. */
static mr_status db_lock(mr_datastore *db)
{
    if (pthread_mutex_lock(&db->lock) != 0) {
        return MR_ERR_IO;
    }
    return MR_OK;
}

static void db_unlock(mr_datastore *db)
{
    (void)pthread_mutex_unlock(&db->lock);
}

static int64_t mr_now_ms(void)
{
    struct timespec ts;
    int64_t sec;
    int64_t ms;

    if (g_now_fn != NULL) {
        return g_now_fn();
    }
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    sec = (int64_t)ts.tv_sec;
    if (sec < 0 || sec > INT64_MAX / 1000) {
        return INT64_MAX;
    }
    ms = (int64_t)(ts.tv_nsec / 1000000L);
    return sec * 1000LL + ms;
}

void mr_store_set_now_fn(int64_t (*now_ms)(void))
{
    g_now_fn = now_ms;
}

static mr_status validate_key(const char *key, size_t key_len)
{
    if (key == NULL || key_len == 0) {
        return MR_ERR_INVALID;
    }
    if (key_len > MR_STORE_KEY_MAX) {
        return MR_ERR_LIMIT;
    }
    if (memchr(key, '\0', key_len) != NULL) {
        return MR_ERR_INVALID;
    }
    return MR_OK;
}

static mr_status validate_value(const void *value, size_t value_len)
{
    if (value == NULL && value_len > 0) {
        return MR_ERR_INVALID;
    }
    if (value_len > MR_STORE_VALUE_MAX) {
        return MR_ERR_LIMIT;
    }
    return MR_OK;
}

/* true quando a escrita cabe no teto. Teto 0 significa sem limite. */
static bool budget_ok(const mr_datastore *db, size_t extra)
{
    size_t next;

    if (db->max_memory_bytes == 0) {
        return true;
    }
    if (extra > db->max_memory_bytes) {
        return false;
    }
    if (db->used_bytes > db->max_memory_bytes - extra) {
        return false;
    }
    next = db->used_bytes + extra;
    return next <= db->max_memory_bytes;
}

static bool payload_fits_alone(const mr_datastore *db, size_t key_len, size_t value_len)
{
    if (db->max_memory_bytes == 0) {
        return true;
    }
    if (key_len > db->max_memory_bytes) {
        return false;
    }
    return value_len <= db->max_memory_bytes - key_len;
}

static bool store_ready(const mr_datastore *db)
{
    return db != NULL && db->table.buckets != NULL;
}

static size_t value_len_of(const mr_entry *entry)
{
    return mr_value_payload(&entry->value);
}

static int add_fits(int64_t current, int64_t delta, int64_t *result)
{
    if (delta > 0 && current > INT64_MAX - delta) {
        return 0;
    }
    if (delta < 0 && current < INT64_MIN - delta) {
        return 0;
    }
    *result = current + delta;
    return 1;
}

static void account_remove(mr_datastore *db, mr_entry *entry)
{
    size_t bytes = entry->key_length + value_len_of(entry);

    if (db->used_bytes >= bytes) {
        db->used_bytes -= bytes;
    } else {
        db->used_bytes = 0;
    }
    mr_entry_free(entry);
}

static int is_expired(const mr_entry *entry, int64_t now)
{
    return entry->expires_at_ms >= 0 && now >= entry->expires_at_ms;
}

static void drop_expired(mr_datastore *db, mr_entry *entry)
{
    mr_entry *removed = mr_ht_remove(&db->table, entry->key, entry->key_length);

    if (removed == NULL) {
        return;
    }
    account_remove(db, removed);
    db->expired_keys++;
}

static void collect_expired(mr_datastore *db)
{
    size_t seen = 0;
    size_t buckets_visited = 0;

    if (db->table.bucket_count == 0) {
        return;
    }

    /* Poucos buckets por comando, para a limpeza não virar um passeio O(n). */
    while (seen < MR_EXPIRE_SCAN_BUDGET && buckets_visited < MR_EXPIRE_SCAN_BUDGET) {
        size_t idx = db->scan_bucket % db->table.bucket_count;
        mr_entry *cur = db->table.buckets[idx];
        int64_t now = mr_now_ms();

        db->scan_bucket++;
        buckets_visited++;
        while (cur != NULL && seen < MR_EXPIRE_SCAN_BUDGET) {
            mr_entry *next = cur->bucket_next;
            seen++;
            if (is_expired(cur, now)) {
                drop_expired(db, cur);
            }
            cur = next;
        }
    }
}

/* Devolve a entrada viva. Se estava expirada, apaga e devolve NULL. */
static mr_entry *find_live(mr_datastore *db, const char *key, size_t key_len)
{
    mr_entry *entry = mr_ht_find(&db->table, key, key_len);

    if (entry == NULL) {
        return NULL;
    }
    if (!is_expired(entry, mr_now_ms())) {
        return entry;
    }
    drop_expired(db, entry);
    return NULL;
}

static mr_status make_room(mr_datastore *db, size_t extra, mr_entry *spare)
{
    while (!budget_ok(db, extra)) {
        mr_entry *victim = db->table.lru_head;
        mr_entry *removed;

        if (db->policy != MR_EVICT_ALLKEYS_LRU) {
            return MR_ERR_LIMIT;
        }
        while (victim != NULL && victim == spare) {
            victim = victim->lru_next;
        }
        if (victim == NULL) {
            return MR_ERR_LIMIT;
        }
        removed = mr_ht_remove(&db->table, victim->key, victim->key_length);
        if (removed == NULL) {
            return MR_ERR_CORRUPT;
        }
        account_remove(db, removed);
        db->evicted_keys++;
    }
    return MR_OK;
}

mr_status mr_store_init(mr_datastore *db, size_t max_memory_bytes)
{
    mr_status status;

    if (db == NULL) {
        return MR_ERR_INVALID;
    }
    if (db->table.buckets != NULL) {
        return MR_ERR_INVALID;
    }

    status = mr_ht_init(&db->table, 0);
    if (status != MR_OK) {
        return status;
    }
    if (pthread_mutex_init(&db->lock, NULL) != 0) {
        mr_ht_destroy(&db->table);
        return MR_ERR_IO;
    }
    db->lock_ready = 1;
    db->max_memory_bytes = max_memory_bytes;
    db->used_bytes = 0;
    db->policy = MR_EVICT_NOEVICTION;
    db->scan_bucket = 0;
    db->expired_keys = 0;
    db->evicted_keys = 0;
    db->commands = 0;
    db->hits = 0;
    db->misses = 0;
    return MR_OK;
}

void mr_store_destroy(mr_datastore *db)
{
    if (db == NULL) {
        return;
    }
    /* Quem destrói garante que nenhum worker ainda entra aqui. */
    if (db->lock_ready) {
        pthread_mutex_destroy(&db->lock);
        db->lock_ready = 0;
    }
    mr_ht_destroy(&db->table);
    db->used_bytes = 0;
    db->max_memory_bytes = 0;
    db->expired_keys = 0;
    db->evicted_keys = 0;
    db->commands = 0;
    db->hits = 0;
    db->misses = 0;
}

mr_status mr_store_set_policy(mr_datastore *db, mr_evict_policy policy)
{
    mr_status status;

    if (!store_ready(db)) {
        return MR_ERR_INVALID;
    }
    if (policy != MR_EVICT_NOEVICTION && policy != MR_EVICT_ALLKEYS_LRU) {
        return MR_ERR_INVALID;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    db->policy = policy;
    db_unlock(db);
    return MR_OK;
}

static mr_status set_locked(mr_datastore *db, const char *key, size_t key_len,
                            const void *value, size_t value_len)
{
    mr_entry *entry;
    mr_value created;
    mr_status status;
    size_t old_len = 0;
    size_t extra;

    if (!store_ready(db)) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = validate_value(value, value_len);
    if (status != MR_OK) {
        return status;
    }
    if (!payload_fits_alone(db, key_len, value_len)) {
        return MR_ERR_LIMIT;
    }

    collect_expired(db);
    memset(&created, 0, sizeof created);
    entry = mr_ht_find(&db->table, key, key_len);
    if (entry != NULL && is_expired(entry, mr_now_ms())) {
        drop_expired(db, entry);
        entry = NULL;
    }

    status = mr_value_init_string(&created, value, value_len);
    if (status != MR_OK) {
        return status;
    }

    if (entry != NULL) {
        old_len = value_len_of(entry);
        extra = value_len > old_len ? value_len - old_len : 0;
        status = make_room(db, extra, entry);
        if (status != MR_OK) {
            mr_value_destroy(&created);
            return status;
        }
        mr_value_destroy(&entry->value);
        entry->value = created;
        entry->expires_at_ms = -1;
        if (db->used_bytes >= old_len) {
            db->used_bytes = db->used_bytes - old_len + value_len;
        } else {
            db->used_bytes = value_len;
        }
        mr_ht_lru_touch(&db->table, entry);
        return MR_OK;
    }

    entry = mr_entry_create(key, key_len);
    if (entry == NULL) {
        mr_value_destroy(&created);
        return MR_ERR_NOMEM;
    }
    entry->value = created;
    status = make_room(db, key_len + value_len, NULL);
    if (status != MR_OK) {
        mr_entry_free(entry);
        return status;
    }
    status = mr_ht_insert(&db->table, entry);
    if (status != MR_OK) {
        mr_entry_free(entry);
        return status;
    }
    db->used_bytes += key_len + value_len;
    return MR_OK;
}

mr_status mr_store_set(mr_datastore *db, const char *key, size_t key_len,
                       const void *value, size_t value_len)
{
    mr_status status;

    if (!store_ready(db)) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = validate_value(value, value_len);
    if (status != MR_OK) {
        return status;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = set_locked(db, key, key_len, value, value_len);
    db_unlock(db);
    return status;
}

static mr_status get_locked(mr_datastore *db, const char *key, size_t key_len, mr_bytes *out)
{
    mr_entry *entry;
    mr_status status;

    if (!store_ready(db) || out == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    out->data = NULL;
    out->length = 0;
    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry == NULL) {
        db->misses++;
        return MR_ERR_NOT_FOUND;
    }
    if (entry->value.type != MR_VALUE_STRING) {
        return MR_ERR_TYPE;
    }
    db->hits++;
    mr_ht_lru_touch(&db->table, entry);
    return mr_bytes_copy(out, entry->value.as.string.data, entry->value.as.string.length);
}

mr_status mr_store_get_copy(mr_datastore *db, const char *key, size_t key_len,
                            mr_bytes *out)
{
    mr_status status;

    if (!store_ready(db) || out == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    out->data = NULL;
    out->length = 0;
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = get_locked(db, key, key_len, out);
    db_unlock(db);
    return status;
}

static mr_status del_locked(mr_datastore *db, const char *key, size_t key_len, bool *was_removed)
{
    mr_entry *entry;
    mr_status status;

    if (!store_ready(db) || was_removed == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    collect_expired(db);
    entry = mr_ht_find(&db->table, key, key_len);
    if (entry == NULL) {
        *was_removed = false;
        return MR_OK;
    }
    if (is_expired(entry, mr_now_ms())) {
        drop_expired(db, entry);
        *was_removed = false;
        return MR_OK;
    }

    entry = mr_ht_remove(&db->table, key, key_len);
    if (entry == NULL) {
        *was_removed = false;
        return MR_OK;
    }
    account_remove(db, entry);
    *was_removed = true;
    return MR_OK;
}

mr_status mr_store_del(mr_datastore *db, const char *key, size_t key_len,
                       bool *was_removed)
{
    mr_status status;

    if (!store_ready(db) || was_removed == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = del_locked(db, key, key_len, was_removed);
    db_unlock(db);
    return status;
}

static mr_status exists_locked(mr_datastore *db, const char *key, size_t key_len, bool *exists)
{
    mr_entry *entry;
    mr_status status;

    if (!store_ready(db) || exists == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry != NULL) {
        mr_ht_lru_touch(&db->table, entry);
    }
    *exists = entry != NULL;
    return MR_OK;
}

mr_status mr_store_exists(mr_datastore *db, const char *key, size_t key_len,
                          bool *exists)
{
    mr_status status;

    if (!store_ready(db) || exists == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = exists_locked(db, key, key_len, exists);
    db_unlock(db);
    return status;
}

static mr_status expire_locked(mr_datastore *db, const char *key, size_t key_len,
                               int64_t ttl_seconds, bool *applied)
{
    mr_entry *entry;
    mr_status status;
    int64_t now;
    int64_t expires;

    if (!store_ready(db) || applied == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry == NULL) {
        *applied = false;
        return MR_OK;
    }
    if (ttl_seconds <= 0) {
        entry = mr_ht_remove(&db->table, key, key_len);
        if (entry != NULL) {
            account_remove(db, entry);
        }
        *applied = true;
        return MR_OK;
    }

    now = mr_now_ms();
    if (ttl_seconds > INT64_MAX / 1000) {
        return MR_ERR_LIMIT;
    }
    expires = ttl_seconds * 1000LL;
    if (now > INT64_MAX - expires) {
        return MR_ERR_LIMIT;
    }
    entry->expires_at_ms = now + expires;
    mr_ht_lru_touch(&db->table, entry);
    *applied = true;
    return MR_OK;
}

mr_status mr_store_expire(mr_datastore *db, const char *key, size_t key_len,
                          int64_t ttl_seconds, bool *applied)
{
    mr_status status;

    if (!store_ready(db) || applied == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = expire_locked(db, key, key_len, ttl_seconds, applied);
    db_unlock(db);
    return status;
}

static mr_status ttl_locked(mr_datastore *db, const char *key, size_t key_len, int64_t *ttl_seconds)
{
    mr_entry *entry;
    mr_status status;
    int64_t now;
    int64_t left;

    if (!store_ready(db) || ttl_seconds == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry == NULL) {
        *ttl_seconds = -2;
        return MR_OK;
    }
    if (entry->expires_at_ms < 0) {
        mr_ht_lru_touch(&db->table, entry);
        *ttl_seconds = -1;
        return MR_OK;
    }

    now = mr_now_ms();
    left = entry->expires_at_ms - now;
    if (left <= 0) {
        drop_expired(db, entry);
        *ttl_seconds = -2;
        return MR_OK;
    }
    mr_ht_lru_touch(&db->table, entry);
    *ttl_seconds = left / 1000LL;
    return MR_OK;
}

mr_status mr_store_ttl(mr_datastore *db, const char *key, size_t key_len,
                       int64_t *ttl_seconds)
{
    mr_status status;

    if (!store_ready(db) || ttl_seconds == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = ttl_locked(db, key, key_len, ttl_seconds);
    db_unlock(db);
    return status;
}

static mr_status persist_locked(mr_datastore *db, const char *key, size_t key_len, bool *cleared)
{
    mr_entry *entry;
    mr_status status;

    if (!store_ready(db) || cleared == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry == NULL || entry->expires_at_ms < 0) {
        if (entry != NULL) {
            mr_ht_lru_touch(&db->table, entry);
        }
        *cleared = false;
        return MR_OK;
    }
    entry->expires_at_ms = -1;
    mr_ht_lru_touch(&db->table, entry);
    *cleared = true;
    return MR_OK;
}

mr_status mr_store_persist(mr_datastore *db, const char *key, size_t key_len,
                           bool *cleared)
{
    mr_status status;

    if (!store_ready(db) || cleared == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = persist_locked(db, key, key_len, cleared);
    db_unlock(db);
    return status;
}

static mr_status add_locked(mr_datastore *db, const char *key, size_t key_len,
                            int64_t delta, int64_t *result)
{
    mr_entry *entry;
    mr_status status;
    int64_t next;

    if (!store_ready(db) || result == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry == NULL) {
        if (!add_fits(0, delta, &next)) {
            return MR_ERR_LIMIT;
        }
        if (!payload_fits_alone(db, key_len, 0)) {
            return MR_ERR_LIMIT;
        }
        entry = mr_entry_create(key, key_len);
        if (entry == NULL) {
            return MR_ERR_NOMEM;
        }
        status = mr_value_init_integer(&entry->value, next);
        if (status != MR_OK) {
            mr_entry_free(entry);
            return status;
        }
        status = make_room(db, key_len, NULL);
        if (status != MR_OK) {
            mr_entry_free(entry);
            return status;
        }
        status = mr_ht_insert(&db->table, entry);
        if (status != MR_OK) {
            mr_entry_free(entry);
            return status;
        }
        db->used_bytes += key_len;
        *result = next;
        return MR_OK;
    }

    if (entry->value.type != MR_VALUE_INTEGER) {
        return MR_ERR_TYPE;
    }
    if (!add_fits(entry->value.as.integer, delta, &next)) {
        return MR_ERR_LIMIT;
    }
    entry->value.as.integer = next;
    mr_ht_lru_touch(&db->table, entry);
    *result = next;
    return MR_OK;
}

mr_status mr_store_add(mr_datastore *db, const char *key, size_t key_len,
                       int64_t delta, int64_t *result)
{
    mr_status status;

    if (!store_ready(db) || result == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = add_locked(db, key, key_len, delta, result);
    db_unlock(db);
    return status;
}

static mr_status list_push_locked(mr_datastore *db, const char *key, size_t key_len,
                                  bool to_left, const void *elem, size_t elem_len,
                                  size_t *new_len)
{
    mr_entry *entry;
    mr_status status;
    mr_bytes discarded = {0};

    if (!store_ready(db) || new_len == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = validate_value(elem, elem_len);
    if (status != MR_OK) {
        return status;
    }

    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry == NULL) {
        if (!payload_fits_alone(db, key_len, elem_len)) {
            return MR_ERR_LIMIT;
        }
        if (key_len > SIZE_MAX - elem_len) {
            return MR_ERR_LIMIT;
        }
        entry = mr_entry_create(key, key_len);
        if (entry == NULL) {
            return MR_ERR_NOMEM;
        }
        status = mr_value_init_list(&entry->value);
        if (status != MR_OK) {
            mr_entry_free(entry);
            return status;
        }
        status = mr_value_list_push(&entry->value, to_left, elem, elem_len);
        if (status != MR_OK) {
            mr_entry_free(entry);
            return status;
        }
        status = make_room(db, key_len + elem_len, NULL);
        if (status != MR_OK) {
            mr_entry_free(entry);
            return status;
        }
        status = mr_ht_insert(&db->table, entry);
        if (status != MR_OK) {
            mr_entry_free(entry);
            return status;
        }
        db->used_bytes += key_len + elem_len;
        *new_len = 1;
        return MR_OK;
    }

    if (entry->value.type != MR_VALUE_LIST) {
        return MR_ERR_TYPE;
    }
    /* Um elemento maior que o teto inteiro não cabe nem esvaziando o resto. */
    if (db->max_memory_bytes != 0 && elem_len > db->max_memory_bytes) {
        return MR_ERR_LIMIT;
    }

    status = mr_value_list_push(&entry->value, to_left, elem, elem_len);
    if (status != MR_OK) {
        return status;
    }
    status = make_room(db, elem_len, entry);
    if (status != MR_OK) {
        if (mr_value_list_pop(&entry->value, to_left, &discarded) == MR_OK) {
            mr_bytes_free(&discarded);
        }
        return status;
    }
    db->used_bytes += elem_len;
    mr_ht_lru_touch(&db->table, entry);
    *new_len = mr_value_list_count(&entry->value);
    return MR_OK;
}

mr_status mr_store_list_push(mr_datastore *db, const char *key, size_t key_len,
                             bool to_left, const void *elem, size_t elem_len,
                             size_t *new_len)
{
    mr_status status;

    if (!store_ready(db) || new_len == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    status = validate_value(elem, elem_len);
    if (status != MR_OK) {
        return status;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = list_push_locked(db, key, key_len, to_left, elem, elem_len, new_len);
    db_unlock(db);
    return status;
}

static mr_status list_pop_locked(mr_datastore *db, const char *key, size_t key_len,
                                 bool from_left, mr_bytes *out, bool *had)
{
    mr_entry *entry;
    mr_status status;
    size_t removed;

    if (!store_ready(db) || out == NULL || had == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    out->data = NULL;
    out->length = 0;
    *had = false;

    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry == NULL) {
        return MR_OK;
    }
    if (entry->value.type != MR_VALUE_LIST) {
        return MR_ERR_TYPE;
    }
    status = mr_value_list_pop(&entry->value, from_left, out);
    if (status == MR_ERR_NOT_FOUND) {
        mr_ht_lru_touch(&db->table, entry);
        return MR_OK;
    }
    if (status != MR_OK) {
        return status;
    }
    removed = out->length;
    if (db->used_bytes >= removed) {
        db->used_bytes -= removed;
    } else {
        db->used_bytes = 0;
    }
    mr_ht_lru_touch(&db->table, entry);
    *had = true;
    return MR_OK;
}

mr_status mr_store_list_pop(mr_datastore *db, const char *key, size_t key_len,
                            bool from_left, mr_bytes *out, bool *had)
{
    mr_status status;

    if (!store_ready(db) || out == NULL || had == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    out->data = NULL;
    out->length = 0;
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = list_pop_locked(db, key, key_len, from_left, out, had);
    db_unlock(db);
    return status;
}

static mr_status list_range_locked(mr_datastore *db, const char *key, size_t key_len,
                                   int64_t start, int64_t stop, mr_bytes **items,
                                   size_t *count)
{
    mr_entry *entry;
    mr_status status;

    if (!store_ready(db) || items == NULL || count == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    *items = NULL;
    *count = 0;

    collect_expired(db);
    entry = find_live(db, key, key_len);
    if (entry == NULL) {
        return MR_OK;
    }
    if (entry->value.type != MR_VALUE_LIST) {
        return MR_ERR_TYPE;
    }
    status = mr_value_list_range(&entry->value, start, stop, items, count);
    if (status == MR_OK) {
        mr_ht_lru_touch(&db->table, entry);
    }
    return status;
}

mr_status mr_store_list_range(mr_datastore *db, const char *key, size_t key_len,
                              int64_t start, int64_t stop, mr_bytes **items,
                              size_t *count)
{
    mr_status status;

    if (!store_ready(db) || items == NULL || count == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }
    *items = NULL;
    *count = 0;
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    status = list_range_locked(db, key, key_len, start, stop, items, count);
    db_unlock(db);
    return status;
}

static size_t table_value_overhead(const mr_hash_table *ht)
{
    size_t extra = 0;
    size_t i;

    for (i = 0; i < ht->bucket_count; i++) {
        mr_entry *cur = ht->buckets[i];
        while (cur != NULL) {
            size_t part = mr_value_overhead(&cur->value);
            if (extra > SIZE_MAX - part) {
                return SIZE_MAX;
            }
            extra += part;
            cur = cur->bucket_next;
        }
    }
    return extra;
}

mr_status mr_store_get_stats(mr_datastore *db, mr_store_stats *out)
{
    mr_status status;
    size_t entries;
    size_t buckets;

    if (!store_ready(db) || out == NULL) {
        return MR_ERR_INVALID;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    collect_expired(db);
    entries = db->table.count * sizeof(mr_entry);
    buckets = db->table.bucket_count * sizeof(mr_entry *);
    out->keys = db->table.count;
    out->used_bytes = db->used_bytes;
    out->max_memory_bytes = db->max_memory_bytes;
    out->estimate_bytes = db->used_bytes + entries + buckets + table_value_overhead(&db->table);
    out->expired_keys = db->expired_keys;
    out->evicted_keys = db->evicted_keys;
    out->commands = db->commands;
    out->hits = db->hits;
    out->misses = db->misses;
    out->policy = db->policy;
    db_unlock(db);
    return MR_OK;
}

static void expire_all(mr_datastore *db)
{
    size_t i;
    int64_t now = mr_now_ms();

    for (i = 0; i < db->table.bucket_count; i++) {
        mr_entry *cur = db->table.buckets[i];
        while (cur != NULL) {
            mr_entry *next = cur->bucket_next;
            if (is_expired(cur, now)) {
                drop_expired(db, cur);
            }
            cur = next;
        }
    }
}

static void clear_entries(mr_datastore *db)
{
    size_t i;

    for (i = 0; i < db->table.bucket_count; i++) {
        mr_entry *cur = db->table.buckets[i];
        while (cur != NULL) {
            mr_entry *next = cur->bucket_next;
            mr_entry_free(cur);
            cur = next;
        }
        db->table.buckets[i] = NULL;
    }
    db->table.count = 0;
    db->table.lru_head = NULL;
    db->table.lru_tail = NULL;
    db->used_bytes = 0;
}

mr_status mr_store_dbsize(mr_datastore *db, size_t *count)
{
    mr_status status;

    if (!store_ready(db) || count == NULL) {
        return MR_ERR_INVALID;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    expire_all(db);
    *count = db->table.count;
    db_unlock(db);
    return MR_OK;
}

mr_status mr_store_keys(mr_datastore *db, mr_bytes **keys, size_t *count)
{
    mr_status status;
    size_t live;
    size_t filled = 0;
    size_t i;
    mr_bytes *out;

    if (!store_ready(db) || keys == NULL || count == NULL) {
        return MR_ERR_INVALID;
    }
    *keys = NULL;
    *count = 0;
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    expire_all(db);
    live = db->table.count;
    if (live > MR_STORE_KEYS_MAX) {
        db_unlock(db);
        return MR_ERR_LIMIT;
    }
    if (live == 0) {
        db_unlock(db);
        return MR_OK;
    }
    out = mr_calloc(live, sizeof(*out));
    if (out == NULL) {
        db_unlock(db);
        return MR_ERR_NOMEM;
    }
    for (i = 0; i < db->table.bucket_count; i++) {
        mr_entry *cur = db->table.buckets[i];
        while (cur != NULL) {
            status = mr_bytes_copy(&out[filled], cur->key, cur->key_length);
            if (status != MR_OK) {
                size_t j;
                for (j = 0; j < filled; j++) {
                    mr_bytes_free(&out[j]);
                }
                mr_free(out);
                db_unlock(db);
                return status;
            }
            filled++;
            cur = cur->bucket_next;
        }
    }
    db_unlock(db);
    *keys = out;
    *count = filled;
    return MR_OK;
}

mr_status mr_store_flush(mr_datastore *db)
{
    mr_status status;

    if (!store_ready(db)) {
        return MR_ERR_INVALID;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    clear_entries(db);
    db_unlock(db);
    return MR_OK;
}

mr_status mr_store_count_command(mr_datastore *db)
{
    mr_status status;

    if (!store_ready(db)) {
        return MR_ERR_INVALID;
    }
    status = db_lock(db);
    if (status != MR_OK) {
        return status;
    }
    db->commands++;
    db_unlock(db);
    return MR_OK;
}
