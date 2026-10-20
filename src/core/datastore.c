#include "core/datastore.h"

#include "core/value.h"

#include <pthread.h>
#include <string.h>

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

static bool store_ready(const mr_datastore *db)
{
    return db != NULL && db->table.buckets != NULL;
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
}

static mr_status set_locked(mr_datastore *db, const char *key, size_t key_len,
                            const void *value, size_t value_len)
{
    mr_entry *entry;
    mr_value created;
    mr_status status;
    size_t old_len = 0;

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

    memset(&created, 0, sizeof(created));
    entry = mr_ht_find(&db->table, key, key_len);

    /*
     * Confere o teto antes de alocar. Em falha de memória ou de limite,
     * a chave antiga continua com o valor que já tinha.
     */
    if (entry != NULL) {
        size_t extra = 0;
        if (entry->value.type == MR_VALUE_STRING) {
            old_len = entry->value.as.string.length;
        }
        if (value_len > old_len) {
            extra = value_len - old_len;
        }
        if (!budget_ok(db, extra)) {
            return MR_ERR_LIMIT;
        }
    } else if (key_len > SIZE_MAX - value_len || !budget_ok(db, key_len + value_len)) {
        return MR_ERR_LIMIT;
    }

    status = mr_value_init_string(&created, value, value_len);
    if (status != MR_OK) {
        return status;
    }

    if (entry != NULL) {
        mr_value_destroy(&entry->value);
        entry->value = created;
        if (db->used_bytes >= old_len) {
            db->used_bytes = db->used_bytes - old_len + value_len;
        }
        return MR_OK;
    }

    entry = mr_entry_create(key, key_len);
    if (entry == NULL) {
        mr_value_destroy(&created);
        return MR_ERR_NOMEM;
    }
    entry->value = created;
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
    entry = mr_ht_find(&db->table, key, key_len);
    if (entry == NULL) {
        return MR_ERR_NOT_FOUND;
    }
    if (entry->value.type != MR_VALUE_STRING) {
        return MR_ERR_TYPE;
    }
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
    size_t value_len = 0;

    if (!store_ready(db) || was_removed == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    entry = mr_ht_remove(&db->table, key, key_len);
    if (entry == NULL) {
        *was_removed = false;
        return MR_OK;
    }

    if (entry->value.type == MR_VALUE_STRING) {
        value_len = entry->value.as.string.length;
    }
    if (db->used_bytes >= key_len + value_len) {
        db->used_bytes -= key_len + value_len;
    } else {
        db->used_bytes = 0;
    }
    mr_entry_free(entry);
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
    mr_status status;

    if (!store_ready(db) || exists == NULL) {
        return MR_ERR_INVALID;
    }
    status = validate_key(key, key_len);
    if (status != MR_OK) {
        return status;
    }

    *exists = mr_ht_find(&db->table, key, key_len) != NULL;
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
