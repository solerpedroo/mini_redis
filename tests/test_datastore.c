#include "test_util.h"

#include "common/alloc.h"
#include "core/datastore.h"
#include "core/value.h"

#include <string.h>

static void test_value(void)
{
    mr_value original = {0};
    mr_value clone = {0};
    mr_value again = {0};

    EXPECT(mr_value_init_string(NULL, "a", 1) == MR_ERR_INVALID);
    EXPECT(mr_value_init_string(&original, NULL, 3) == MR_ERR_INVALID);
    EXPECT(original.type == MR_VALUE_NONE);

    EXPECT(mr_value_init_string(&original, "ana", 3) == MR_OK);
    EXPECT(original.type == MR_VALUE_STRING);
    EXPECT(original.as.string.length == 3);
    EXPECT(memcmp(original.as.string.data, "ana", 3) == 0);
    /* Init em valor já preenchido não pode vazar a cópia anterior. */
    EXPECT(mr_value_init_string(&original, "z", 1) == MR_ERR_INVALID);
    EXPECT(memcmp(original.as.string.data, "ana", 3) == 0);

    EXPECT(mr_value_clone(&clone, &original) == MR_OK);
    EXPECT(clone.as.string.data != original.as.string.data);
    EXPECT(clone.as.string.length == 3);
    EXPECT(memcmp(clone.as.string.data, "ana", 3) == 0);

    mr_value_destroy(&original);
    mr_value_destroy(&original);
    mr_value_destroy(&clone);
    mr_value_destroy(NULL);

    memset(&original, 0, sizeof original);
    memset(&again, 0, sizeof again);
    again.type = MR_VALUE_INTEGER;
    again.as.integer = 7;
    EXPECT(mr_value_clone(&original, &again) == MR_OK);
    EXPECT(original.type == MR_VALUE_INTEGER);
    EXPECT(original.as.integer == 7);
    mr_value_destroy(&original);
    mr_value_destroy(&again);

    memset(&original, 0, sizeof original);
    EXPECT(mr_value_init_string(&original, "", 0) == MR_OK);
    EXPECT(original.as.string.length == 0);
    EXPECT(original.as.string.data != NULL);
    EXPECT(original.as.string.data[0] == '\0');
    mr_value_destroy(&original);

    mr_alloc_fail_next();
    EXPECT(mr_value_init_string(&original, "x", 1) == MR_ERR_NOMEM);
    EXPECT(original.type == MR_VALUE_NONE);
    mr_alloc_reset_fail();
}

static void test_store_basic(void)
{
    mr_datastore db = {0};
    mr_bytes got = {0};
    bool exists = false;
    bool removed = true;
    unsigned i;

    EXPECT(mr_store_init(NULL, 0) == MR_ERR_INVALID);
    EXPECT(mr_store_init(&db, 0) == MR_OK);
    EXPECT(mr_store_init(&db, 0) == MR_ERR_INVALID);

    EXPECT(mr_store_get_copy(&db, "nome", 4, &got) == MR_ERR_NOT_FOUND);
    EXPECT(got.data == NULL);
    EXPECT(mr_store_exists(&db, "nome", 4, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_del(&db, "nome", 4, &removed) == MR_OK);
    EXPECT(removed == false);

    EXPECT(mr_store_set(&db, "nome", 4, "Ana", 3) == MR_OK);
    EXPECT(mr_store_exists(&db, "nome", 4, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_get_copy(&db, "nome", 4, &got) == MR_OK);
    EXPECT(got.length == 3);
    EXPECT(memcmp(got.data, "Ana", 3) == 0);
    mr_bytes_free(&got);

    /* Sobrescrever troca o valor e não deixa a chave duplicada. */
    for (i = 0; i < 5; i++) {
        EXPECT(mr_store_set(&db, "nome", 4, "Bia", 3) == MR_OK);
    }
    EXPECT(mr_store_set(&db, "outro", 5, "x", 1) == MR_OK);
    EXPECT(mr_store_get_copy(&db, "nome", 4, &got) == MR_OK);
    EXPECT(got.length == 3 && memcmp(got.data, "Bia", 3) == 0);
    mr_bytes_free(&got);

    EXPECT(mr_store_set(&db, "nome", 4, "", 0) == MR_OK);
    EXPECT(mr_store_get_copy(&db, "nome", 4, &got) == MR_OK);
    EXPECT(got.length == 0);
    EXPECT(got.data != NULL && got.data[0] == '\0');
    mr_bytes_free(&got);

    EXPECT(mr_store_del(&db, "nome", 4, &removed) == MR_OK);
    EXPECT(removed == true);
    EXPECT(mr_store_exists(&db, "nome", 4, &exists) == MR_OK);
    EXPECT(exists == false);
    EXPECT(mr_store_exists(&db, "outro", 5, &exists) == MR_OK);
    EXPECT(exists == true);
    EXPECT(mr_store_del(&db, "nome", 4, &removed) == MR_OK);
    EXPECT(removed == false);

    mr_store_destroy(&db);
    mr_store_destroy(&db);
    mr_store_destroy(NULL);
}

static void test_store_limits_and_oom(void)
{
    mr_datastore db = {0};
    mr_datastore wide = {0};
    mr_bytes got = {0};
    bool exists = false;
    char key[MR_STORE_KEY_MAX];
    char nul_key[3] = {'a', '\0', 'b'};
    char one = 'x';

    EXPECT(mr_store_init(&wide, 0) == MR_OK);
    memset(key, 'k', sizeof key);
    EXPECT(mr_store_set(&wide, key, MR_STORE_KEY_MAX, "v", 1) == MR_OK);
    EXPECT(mr_store_set(&wide, key, MR_STORE_KEY_MAX + 1, "v", 1) == MR_ERR_LIMIT);
    mr_store_destroy(&wide);

    EXPECT(mr_store_init(&db, 8) == MR_OK);

    EXPECT(mr_store_set(&db, "", 0, "a", 1) == MR_ERR_INVALID);
    EXPECT(mr_store_set(&db, NULL, 1, "a", 1) == MR_ERR_INVALID);
    EXPECT(mr_store_set(&db, nul_key, 3, "a", 1) == MR_ERR_INVALID);
    EXPECT(mr_store_set(&db, "k", 1, NULL, 2) == MR_ERR_INVALID);
    EXPECT(mr_store_set(&db, "k", 1, &one, MR_STORE_VALUE_MAX + 1) == MR_ERR_LIMIT);
    EXPECT(mr_store_exists(&db, "k", 1, &exists) == MR_OK);
    EXPECT(exists == false);

    EXPECT(mr_store_set(&db, "abcd", 4, "12345", 5) == MR_ERR_LIMIT);

    EXPECT(mr_store_set(&db, "ab", 2, "cd", 2) == MR_OK);
    EXPECT(db.used_bytes == 4);

    /* Crescer acima do teto não apaga o valor que já estava lá. */
    EXPECT(mr_store_set(&db, "ab", 2, "123456789", 9) == MR_ERR_LIMIT);
    EXPECT(mr_store_get_copy(&db, "ab", 2, &got) == MR_OK);
    EXPECT(got.length == 2 && memcmp(got.data, "cd", 2) == 0);
    mr_bytes_free(&got);

    mr_alloc_fail_next();
    EXPECT(mr_store_set(&db, "ab", 2, "zz", 2) == MR_ERR_NOMEM);
    EXPECT(mr_store_get_copy(&db, "ab", 2, &got) == MR_OK);
    EXPECT(got.length == 2 && memcmp(got.data, "cd", 2) == 0);
    mr_bytes_free(&got);

    mr_alloc_fail_next();
    EXPECT(mr_store_set(&db, "xy", 2, "z", 1) == MR_ERR_NOMEM);
    EXPECT(mr_store_exists(&db, "xy", 2, &exists) == MR_OK);
    EXPECT(exists == false);

    mr_alloc_fail_next();
    EXPECT(mr_store_get_copy(&db, "ab", 2, &got) == MR_ERR_NOMEM);
    EXPECT(got.data == NULL);
    mr_alloc_reset_fail();

    EXPECT(mr_store_set(NULL, "ab", 2, "cd", 2) == MR_ERR_INVALID);
    EXPECT(mr_store_del(&db, "ab", 2, NULL) == MR_ERR_INVALID);
    EXPECT(mr_store_exists(&db, "ab", 2, NULL) == MR_ERR_INVALID);

    mr_store_destroy(&db);
}

int test_datastore(void)
{
    test_value();
    test_store_basic();
    test_store_limits_and_oom();
    return mr_test_report("datastore");
}
