#ifndef MR_ALLOC_H
#define MR_ALLOC_H

#include <stddef.h>

/*
 * Envoltório em volta de malloc/calloc/realloc.
 * mr_calloc recusa count*size que estouraria size_t, em vez de alocar
 * um bloco menor do que o chamador imagina.
 *
 * mr_realloc segue a regra do realloc padrão: em falha o ponteiro original
 * continua válido e o chamador é quem libera. Atribua o retorno a um
 * ponteiro temporário e só substitua o original depois do sucesso.
 *
 * As funções de falha injetada existem para os testes de rehash. Em uso
 * normal elas ficam desligadas e não mudam o comportamento.
 */

void *mr_malloc(size_t size);
void *mr_calloc(size_t count, size_t size);
void *mr_realloc(void *ptr, size_t size);
void mr_free(void *ptr);

/* A próxima chamada que realmente for alocar devolve NULL, uma vez. */
void mr_alloc_fail_next(void);

/* Cancela uma falha armada e ainda não consumida. */
void mr_alloc_reset_fail(void);

#endif
