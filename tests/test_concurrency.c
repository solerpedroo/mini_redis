#define _GNU_SOURCE

#include "core/datastore.h"
#include "test_util.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define MR_CONC_THREADS 8
#define MR_CONC_ROUNDS 40

typedef struct mr_conc_worker {
    mr_datastore *db;
    int id;
    int errors;
} mr_conc_worker;

/* Sem EXPECT aqui: o contador do harness é static e não é atômico. */
static void *worker_fn(void *arg)
{
    mr_conc_worker *worker = arg;
    int round;

    for (round = 0; round < MR_CONC_ROUNDS; round++) {
        char key[32];
        char value[32];
        mr_bytes got = {0};
        bool removed = false;
        int key_len;
        int value_len;

        key_len = snprintf(key, sizeof key, "k-%d-%d", worker->id, round);
        value_len = snprintf(value, sizeof value, "v-%d-%d", worker->id, round);
        if (key_len <= 0 || value_len <= 0) {
            worker->errors++;
            continue;
        }
        if (mr_store_set(worker->db, key, (size_t)key_len, value, (size_t)value_len) != MR_OK) {
            worker->errors++;
            continue;
        }
        if (mr_store_get_copy(worker->db, key, (size_t)key_len, &got) != MR_OK ||
            got.length != (size_t)value_len ||
            memcmp(got.data, value, (size_t)value_len) != 0) {
            worker->errors++;
        }
        mr_bytes_free(&got);
        if (mr_store_del(worker->db, key, (size_t)key_len, &removed) != MR_OK || !removed) {
            worker->errors++;
        }
    }

    {
        char shared[8];
        int shared_len = snprintf(shared, sizeof shared, "t%d", worker->id);
        if (shared_len <= 0 ||
            mr_store_set(worker->db, "shared", 6, shared, (size_t)shared_len) != MR_OK) {
            worker->errors++;
        }
    }
    return NULL;
}

static int value_is_one_of(const mr_bytes *got)
{
    int id;

    if (got->data == NULL || got->length != 2 || got->data[0] != 't') {
        return 0;
    }
    for (id = 0; id < MR_CONC_THREADS; id++) {
        char expect[8];
        int n = snprintf(expect, sizeof expect, "t%d", id);
        if (n == 2 && memcmp(got->data, expect, 2) == 0) {
            return 1;
        }
    }
    return 0;
}

int test_concurrency(void)
{
    mr_datastore db = {0};
    mr_conc_worker workers[MR_CONC_THREADS];
    pthread_t threads[MR_CONC_THREADS];
    mr_bytes got = {0};
    int i;
    int started = 0;

    EXPECT(mr_store_init(&db, 0) == MR_OK);

    for (i = 0; i < MR_CONC_THREADS; i++) {
        workers[i].db = &db;
        workers[i].id = i;
        workers[i].errors = 0;
        if (pthread_create(&threads[i], NULL, worker_fn, &workers[i]) != 0) {
            workers[i].errors = 1;
            break;
        }
        started++;
    }

    for (i = 0; i < started; i++) {
        EXPECT(pthread_join(threads[i], NULL) == 0);
    }

    EXPECT(started == MR_CONC_THREADS);
    for (i = 0; i < MR_CONC_THREADS; i++) {
        EXPECT(workers[i].errors == 0);
    }

    EXPECT(mr_store_get_copy(&db, "shared", 6, &got) == MR_OK);
    EXPECT(value_is_one_of(&got));
    mr_bytes_free(&got);
    /* Chaves únicas foram apagadas. Sobrou só "shared" + "tN". */
    EXPECT(db.used_bytes == 8);

    mr_store_destroy(&db);
    return mr_test_report("concurrency");
}
