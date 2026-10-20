#include "common/alloc.h"

#include <stdint.h>
#include <stdlib.h>

/* 1 = a próxima alocação real falha e o flag volta para 0. */
static int g_fail_next = 0;

void mr_alloc_fail_next(void)
{
    g_fail_next = 1;
}

void mr_alloc_reset_fail(void)
{
    g_fail_next = 0;
}

/* Devolve 1 se esta tentativa deve falhar de propósito. */
static int alloc_should_fail(void)
{
    if (g_fail_next) {
        g_fail_next = 0;
        return 1;
    }
    return 0;
}

void *mr_malloc(size_t size)
{
    if (alloc_should_fail()) {
        return NULL;
    }
    return malloc(size);
}

void *mr_calloc(size_t count, size_t size)
{
    /* count * size estouraria size_t: recusa antes de chamar calloc. */
    if (count != 0 && size > SIZE_MAX / count) {
        return NULL;
    }
    if (alloc_should_fail()) {
        return NULL;
    }
    return calloc(count, size);
}

void *mr_realloc(void *ptr, size_t size)
{
    if (alloc_should_fail()) {
        return NULL;
    }
    return realloc(ptr, size);
}

void mr_free(void *ptr)
{
    free(ptr);
}
