#include "common/bytes.h"

#include "common/alloc.h"

#include <stdint.h>
#include <string.h>

mr_status mr_bytes_copy(mr_bytes *out, const void *data, size_t len)
{
    unsigned char *copy;

    if (out == NULL) {
        return MR_ERR_INVALID;
    }
    out->data = NULL;
    out->length = 0;

    if (data == NULL && len > 0) {
        return MR_ERR_INVALID;
    }
    /* +1 do terminador de depuração não pode estourar size_t. */
    if (len == SIZE_MAX) {
        return MR_ERR_LIMIT;
    }

    copy = mr_malloc(len + 1);
    if (copy == NULL) {
        return MR_ERR_NOMEM;
    }
    if (len > 0) {
        memcpy(copy, data, len);
    }
    copy[len] = '\0';

    out->data = copy;
    out->length = len;
    return MR_OK;
}

void mr_bytes_free(mr_bytes *bytes)
{
    if (bytes == NULL) {
        return;
    }
    mr_free(bytes->data);
    bytes->data = NULL;
    bytes->length = 0;
}
