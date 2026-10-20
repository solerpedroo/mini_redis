#ifndef MR_BYTES_H
#define MR_BYTES_H

/*
 * Bloco de bytes com tamanho explícito.
 * Não depende de '\0' no meio do conteúdo. A cópia ainda guarda um '\0'
 * depois do último byte só para facilitar depuração; length não o conta.
 *
 * mr_bytes_copy entrega memória do chamador. mr_bytes_free libera.
 * out precisa estar zerado ou já liberado: a função sobrescreve o struct
 * e não libera um data anterior.
 */

#include "common/status.h"

#include <stddef.h>

typedef struct mr_bytes {
    unsigned char *data;
    size_t length;
} mr_bytes;

mr_status mr_bytes_copy(mr_bytes *out, const void *data, size_t len);
void mr_bytes_free(mr_bytes *bytes);

#endif
