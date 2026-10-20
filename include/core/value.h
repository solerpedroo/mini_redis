#ifndef MR_VALUE_H
#define MR_VALUE_H

/*
 * Valor guardado numa chave.
 * Nesta fase só STRING está implementado. INTEGER e LIST existem no enum
 * para o tipo não mudar na fase 6; cloná-los agora devolve MR_ERR_TYPE.
 *
 * A cópia de string é profunda: o valor não aponta para o buffer de quem chamou.
 * out de init/clone precisa estar zerado (type == MR_VALUE_NONE).
 */

#include "common/bytes.h"
#include "common/status.h"

#include <stdint.h>

typedef enum mr_value_type {
    MR_VALUE_NONE = 0,
    MR_VALUE_STRING = 1,
    MR_VALUE_INTEGER = 2,
    MR_VALUE_LIST = 3
} mr_value_type;

typedef struct mr_value {
    mr_value_type type;
    union {
        mr_bytes string;
        int64_t integer;
    } as;
} mr_value;

mr_status mr_value_init_string(mr_value *out, const void *data, size_t len);
void mr_value_destroy(mr_value *value);
mr_status mr_value_clone(mr_value *out, const mr_value *source);

#endif
