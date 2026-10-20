#include "test_util.h"

#include "common/alloc.h"
#include "core/hashtable.h"

#include <stdio.h>
#include <string.h>

static mr_status put_key(mr_hash_table *ht, const char *key)
{
    mr_entry *entry = mr_entry_create(key, strlen(key));
    mr_status status;

    if (entry == NULL) {
        return MR_ERR_NOMEM;
    }
    status = mr_ht_insert(ht, entry);
    if (status != MR_OK) {
        mr_entry_free(entry);
    }
    return status;
}

static void test_fnv1a_vectors(void)
{
    /* Vetores conhecidos do FNV-1a 64-bit. */
    EXPECT(mr_hash_fnv1a("", 0) == 0xcbf29ce484222325ULL);
    EXPECT(mr_hash_fnv1a("a", 1) == 0xaf63dc4c8601ec8cULL);
    EXPECT(mr_hash_fnv1a("foobar", 6) == 0x85944171f73967e8ULL);
    EXPECT(mr_hash_fnv1a(NULL, 0) == 0xcbf29ce484222325ULL);
    EXPECT(mr_hash_fnv1a(NULL, 4) == 0);
}

static void test_init_and_empty(void)
{
    mr_hash_table ht = {0};

    EXPECT(mr_ht_init(NULL, 8) == MR_ERR_INVALID);
    EXPECT(mr_ht_init(&ht, 0) == MR_OK);
    EXPECT(mr_ht_bucket_count(&ht) == MR_HT_DEFAULT_BUCKETS);
    EXPECT(mr_ht_count(&ht) == 0);
    EXPECT(mr_ht_find(&ht, "nada", 4) == NULL);
    EXPECT(mr_ht_remove(&ht, "nada", 4) == NULL);

    /* Segunda inicialização sem destroy é recusada. */
    EXPECT(mr_ht_init(&ht, 8) == MR_ERR_INVALID);
    EXPECT(mr_ht_bucket_count(&ht) == MR_HT_DEFAULT_BUCKETS);

    mr_ht_destroy(&ht);
    mr_ht_destroy(&ht);
    /* Depois do destroy a struct volta a aceitar init. */
    EXPECT(mr_ht_init(&ht, 4) == MR_OK);
    EXPECT(mr_ht_bucket_count(&ht) == 4);
    mr_ht_destroy(&ht);
    mr_ht_destroy(NULL);

    EXPECT(mr_ht_count(NULL) == 0);
    EXPECT(mr_ht_bucket_count(NULL) == 0);
    EXPECT(mr_entry_create(NULL, 0) == NULL);
    EXPECT(mr_ht_insert(&ht, NULL) == MR_ERR_INVALID);
    mr_entry_free(NULL);
}

static void test_insert_find_replace_remove(void)
{
    mr_hash_table ht = {0};
    mr_entry *first;
    mr_entry *second;
    mr_entry *removed;

    EXPECT(mr_ht_init(&ht, 8) == MR_OK);

    first = mr_entry_create("nome", 4);
    second = mr_entry_create("nome", 4);
    EXPECT(first != NULL && second != NULL && first != second);

    EXPECT(mr_ht_insert(&ht, first) == MR_OK);
    EXPECT(mr_ht_count(&ht) == 1);
    EXPECT(mr_ht_find(&ht, "nome", 4) == first);

    /* Inserir o mesmo ponteiro de novo não duplica nem libera. */
    EXPECT(mr_ht_insert(&ht, first) == MR_OK);
    EXPECT(mr_ht_count(&ht) == 1);
    EXPECT(mr_ht_find(&ht, "nome", 4) == first);

    /* Outra entrada com a mesma chave substitui a antiga. */
    EXPECT(mr_ht_insert(&ht, second) == MR_OK);
    EXPECT(mr_ht_count(&ht) == 1);
    EXPECT(mr_ht_find(&ht, "nome", 4) == second);

    removed = mr_ht_remove(&ht, "nome", 4);
    EXPECT(removed == second);
    EXPECT(mr_ht_count(&ht) == 0);
    EXPECT(mr_ht_find(&ht, "nome", 4) == NULL);
    mr_entry_free(removed);

    EXPECT(mr_ht_remove(&ht, "nome", 4) == NULL);
    mr_ht_destroy(&ht);
}

static void test_empty_and_binary_keys(void)
{
    mr_hash_table ht = {0};
    char binary[] = {'a', '\0', 'b', 'c'};
    mr_entry *empty;
    mr_entry *raw;
    mr_entry *removed;

    EXPECT(mr_ht_init(&ht, 4) == MR_OK);

    empty = mr_entry_create("", 0);
    EXPECT(empty != NULL);
    EXPECT(mr_ht_insert(&ht, empty) == MR_OK);
    EXPECT(mr_ht_find(&ht, "", 0) == empty);
    EXPECT(mr_ht_find(&ht, "x", 1) == NULL);

    raw = mr_entry_create(binary, sizeof binary);
    EXPECT(raw != NULL);
    EXPECT(mr_ht_insert(&ht, raw) == MR_OK);
    EXPECT(mr_ht_find(&ht, binary, sizeof binary) == raw);
    /* Os 4 bytes não são a chave "a". O tamanho faz parte da identidade. */
    EXPECT(mr_ht_find(&ht, "a", 1) == NULL);
    EXPECT(mr_ht_count(&ht) == 2);

    removed = mr_ht_remove(&ht, "", 0);
    EXPECT(removed == empty);
    mr_entry_free(removed);
    EXPECT(mr_ht_find(&ht, "", 0) == NULL);
    EXPECT(mr_ht_find(&ht, binary, sizeof binary) == raw);

    mr_ht_destroy(&ht);
}

static void test_bucket_collisions(void)
{
    mr_hash_table ht = {0};
    char keys[3][16];
    size_t lens[3];
    size_t found = 0;
    size_t buckets;
    unsigned i;

    EXPECT(mr_ht_init(&ht, 8) == MR_OK);
    buckets = mr_ht_bucket_count(&ht);

    /*
     * Procura 3 chaves que caem no bucket 0. Inserir na cabeça deixa a
     * corrente na ordem keys[2] -> keys[1] -> keys[0].
     */
    for (i = 0; i < 100000u && found < 3; i++) {
        char buf[16];
        int n = snprintf(buf, sizeof buf, "c%u", i);
        uint64_t hash;

        if (n < 0 || (size_t)n >= sizeof buf) {
            continue;
        }
        hash = mr_hash_fnv1a(buf, (size_t)n);
        if ((size_t)(hash % (uint64_t)buckets) != 0) {
            continue;
        }
        memcpy(keys[found], buf, (size_t)n + 1);
        lens[found] = (size_t)n;
        found++;
    }
    EXPECT(found == 3);
    if (found != 3) {
        mr_ht_destroy(&ht);
        return;
    }

    for (i = 0; i < 3; i++) {
        mr_entry *entry = mr_entry_create(keys[i], lens[i]);
        EXPECT(entry != NULL);
        EXPECT(mr_ht_insert(&ht, entry) == MR_OK);
    }
    EXPECT(mr_ht_bucket_length(&ht, 0) == 3);
    EXPECT(mr_ht_count(&ht) == 3);

    /* Cabeça da corrente. */
    {
        mr_entry *head = mr_ht_remove(&ht, keys[2], lens[2]);
        EXPECT(head != NULL);
        mr_entry_free(head);
    }
    EXPECT(mr_ht_bucket_length(&ht, 0) == 2);
    EXPECT(mr_ht_find(&ht, keys[2], lens[2]) == NULL);
    EXPECT(mr_ht_find(&ht, keys[1], lens[1]) != NULL);
    EXPECT(mr_ht_find(&ht, keys[0], lens[0]) != NULL);

    /* Recoloca a cabeça para a corrente voltar a ter 3 nós. */
    {
        mr_entry *again = mr_entry_create(keys[2], lens[2]);
        EXPECT(again != NULL);
        EXPECT(mr_ht_insert(&ht, again) == MR_OK);
    }
    EXPECT(mr_ht_bucket_length(&ht, 0) == 3);

    /* Meio da corrente: keys[2] -> keys[1] -> keys[0]. */
    {
        mr_entry *middle = mr_ht_remove(&ht, keys[1], lens[1]);
        EXPECT(middle != NULL);
        mr_entry_free(middle);
    }
    EXPECT(mr_ht_bucket_length(&ht, 0) == 2);
    EXPECT(mr_ht_find(&ht, keys[1], lens[1]) == NULL);
    EXPECT(mr_ht_find(&ht, keys[2], lens[2]) != NULL);
    EXPECT(mr_ht_find(&ht, keys[0], lens[0]) != NULL);

    /* Cauda. */
    {
        mr_entry *tail = mr_ht_remove(&ht, keys[0], lens[0]);
        EXPECT(tail != NULL);
        mr_entry_free(tail);
    }
    EXPECT(mr_ht_bucket_length(&ht, 0) == 1);
    EXPECT(mr_ht_find(&ht, keys[0], lens[0]) == NULL);
    EXPECT(mr_ht_find(&ht, keys[2], lens[2]) != NULL);

    mr_ht_destroy(&ht);
}

static void test_rehash_and_alloc_failure(void)
{
    mr_hash_table ht = {0};
    mr_entry *extra;
    unsigned i;

    EXPECT(mr_ht_init(&ht, 4) == MR_OK);

    /*
     * 4 buckets * 0.75 = 3. A 4ª chave nova é a primeira que passa de 0.75,
     * então o rehash para 8 acontece antes dela entrar.
     */
    for (i = 0; i < 3; i++) {
        char key[16];
        int n = snprintf(key, sizeof key, "r%u", i);
        EXPECT(n > 0);
        EXPECT(put_key(&ht, key) == MR_OK);
    }
    EXPECT(mr_ht_count(&ht) == 3);
    EXPECT(mr_ht_bucket_count(&ht) == 4);

    extra = mr_entry_create("grow", 4);
    EXPECT(extra != NULL);
    mr_alloc_fail_next();
    EXPECT(mr_ht_insert(&ht, extra) == MR_ERR_NOMEM);
    /* Falhou: a entrada segue com o teste e a tabela não cresceu. */
    EXPECT(mr_ht_count(&ht) == 3);
    EXPECT(mr_ht_bucket_count(&ht) == 4);
    EXPECT(mr_ht_find(&ht, "r0", 2) != NULL);
    EXPECT(mr_ht_find(&ht, "r1", 2) != NULL);
    EXPECT(mr_ht_find(&ht, "r2", 2) != NULL);
    EXPECT(mr_ht_find(&ht, "grow", 4) == NULL);
    mr_entry_free(extra);

    EXPECT(put_key(&ht, "grow") == MR_OK);
    EXPECT(mr_ht_count(&ht) == 4);
    EXPECT(mr_ht_bucket_count(&ht) == 8);

    for (i = 0; i < 4; i++) {
        char key[16];
        if (i < 3) {
            snprintf(key, sizeof key, "r%u", i);
        } else {
            snprintf(key, sizeof key, "grow");
        }
        EXPECT(mr_ht_find(&ht, key, strlen(key)) != NULL);
    }

    mr_ht_destroy(&ht);
}

static void test_many_keys(void)
{
    enum { N = 100000 };
    mr_hash_table ht = {0};
    unsigned i;
    size_t buckets_after_insert;

    EXPECT(mr_ht_init(&ht, 0) == MR_OK);

    for (i = 0; i < (unsigned)N; i++) {
        char key[32];
        int n = snprintf(key, sizeof key, "k%u", i);
        if (n < 0 || (size_t)n >= sizeof key || put_key(&ht, key) != MR_OK) {
            EXPECT(0);
            break;
        }
    }
    EXPECT(mr_ht_count(&ht) == (size_t)N);

    buckets_after_insert = mr_ht_bucket_count(&ht);
    /* 100 mil chaves com load máximo 0.75 não cabem nos 64 buckets iniciais. */
    EXPECT(buckets_after_insert > MR_HT_DEFAULT_BUCKETS);

    for (i = 0; i < (unsigned)N; i++) {
        char key[32];
        int n = snprintf(key, sizeof key, "k%u", i);
        if (n < 0 || mr_ht_find(&ht, key, (size_t)n) == NULL) {
            EXPECT(0);
            break;
        }
    }

    /* Remove as chaves pares e confere que as ímpares continuam lá. */
    for (i = 0; i < (unsigned)N; i += 2) {
        char key[32];
        mr_entry *removed;
        int n = snprintf(key, sizeof key, "k%u", i);
        if (n < 0) {
            EXPECT(0);
            break;
        }
        removed = mr_ht_remove(&ht, key, (size_t)n);
        if (removed == NULL) {
            EXPECT(0);
            break;
        }
        mr_entry_free(removed);
    }
    EXPECT(mr_ht_count(&ht) == (size_t)N / 2);

    for (i = 0; i < (unsigned)N; i++) {
        char key[32];
        mr_entry *found;
        int n = snprintf(key, sizeof key, "k%u", i);
        if (n < 0) {
            EXPECT(0);
            break;
        }
        found = mr_ht_find(&ht, key, (size_t)n);
        if ((i % 2u == 0 && found != NULL) || (i % 2u == 1 && found == NULL)) {
            EXPECT(0);
            break;
        }
    }

    for (i = 1; i < (unsigned)N; i += 2) {
        char key[32];
        mr_entry *removed;
        int n = snprintf(key, sizeof key, "k%u", i);
        if (n < 0) {
            EXPECT(0);
            break;
        }
        removed = mr_ht_remove(&ht, key, (size_t)n);
        if (removed == NULL) {
            EXPECT(0);
            break;
        }
        mr_entry_free(removed);
    }
    EXPECT(mr_ht_count(&ht) == 0);
    EXPECT(mr_ht_bucket_count(&ht) == buckets_after_insert);

    mr_ht_destroy(&ht);
}

static void test_init_oom(void)
{
    mr_hash_table ht = {0};

    /*
     * SIZE_MAX buckets não cabem. A tabela zerada permanece zerada,
     * então destroy é seguro.
     */
    EXPECT(mr_ht_init(&ht, SIZE_MAX) == MR_ERR_NOMEM);
    EXPECT(ht.buckets == NULL);
    mr_ht_destroy(&ht);
}

int test_hashtable(void)
{
    test_fnv1a_vectors();
    test_init_and_empty();
    test_insert_find_replace_remove();
    test_empty_and_binary_keys();
    test_bucket_collisions();
    test_rehash_and_alloc_failure();
    test_init_oom();
    test_many_keys();
    return mr_test_report("hashtable");
}
