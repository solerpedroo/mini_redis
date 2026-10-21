#ifndef MR_VALUE_H
#define MR_VALUE_H

/*
 * Valor guardado numa chave: STRING, INTEGER ou LIST.
 *
 * A cópia é profunda. out de init/clone precisa estar zerado
 * (type == MR_VALUE_NONE). mr_value_destroy pode ser chamado mais de uma vez.
 *
 * A lista é duplamente encadeada. A cabeça é o lado esquerdo (índice 0):
 * LPUSH e LPOP mexem na cabeça, RPUSH e RPOP na cauda. Cada elemento é uma
 * cópia. Lista vazia continua sendo uma lista.
 *
 * Não há conversão implícita entre tipos. Quem troca o tipo é o SET,
 * que destrói o valor anterior.
 */

#include "common/bytes.h"
#include "common/status.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MR_LIST_MAX_COUNT 1000000u
#define MR_LIST_RANGE_MAX 1024u

typedef enum mr_value_type {
    MR_VALUE_NONE = 0,
    MR_VALUE_STRING = 1,
    MR_VALUE_INTEGER = 2,
    MR_VALUE_LIST = 3
} mr_value_type;

typedef struct mr_list mr_list;

typedef struct mr_value {
    mr_value_type type;
    union {
        mr_bytes string;
        int64_t integer;
        mr_list *list;
    } as;
} mr_value;

mr_status mr_value_init_string(mr_value *out, const void *data, size_t len);
mr_status mr_value_init_integer(mr_value *out, int64_t number);
mr_status mr_value_init_list(mr_value *out);
void mr_value_destroy(mr_value *value);
mr_status mr_value_clone(mr_value *out, const mr_value *source);

/* Bytes do conteúdo (string, soma dos elementos, ou 0 no inteiro). */
size_t mr_value_payload(const mr_value *value);
/* Nós da lista, fora do payload. 0 para string e inteiro. */
size_t mr_value_overhead(const mr_value *value);

mr_status mr_value_list_push(mr_value *value, bool to_left, const void *data, size_t len);
/* NOT_FOUND se a lista está vazia. out recebe uma cópia do chamador. */
mr_status mr_value_list_pop(mr_value *value, bool from_left, mr_bytes *out);
size_t mr_value_list_count(const mr_value *value);

/*
 * Copia o intervalo inclusivo. Índice negativo conta da cauda (-1 é o último).
 * Intervalo vazio devolve count 0 e items NULL. Mais de MR_LIST_RANGE_MAX
 * elementos devolve MR_ERR_LIMIT e não aloca.
 * *items pertence ao chamador: liberar cada mr_bytes e depois o vetor.
 */
mr_status mr_value_list_range(const mr_value *value, int64_t start, int64_t stop,
                              mr_bytes **items, size_t *count);

/* Percorre da cabeça para a cauda. Para no primeiro status diferente de MR_OK. */
mr_status mr_value_list_foreach(const mr_value *value,
                                mr_status (*visit)(const void *data, size_t len, void *ctx),
                                void *ctx);

#endif
