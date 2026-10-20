#include "core/value.h"

#include <string.h>

mr_status mr_value_init_string(mr_value *out, const void *data, size_t len)
{
    mr_bytes copy;
    mr_status status;

    if (out == NULL || out->type != MR_VALUE_NONE) {
        return MR_ERR_INVALID;
    }

    status = mr_bytes_copy(&copy, data, len);
    if (status != MR_OK) {
        return status;
    }

    out->type = MR_VALUE_STRING;
    out->as.string = copy;
    return MR_OK;
}

void mr_value_destroy(mr_value *value)
{
    if (value == NULL) {
        return;
    }
    if (value->type == MR_VALUE_STRING) {
        mr_bytes_free(&value->as.string);
    }
    /* INTEGER ainda não aloca. LIST entra na fase 6. */
    memset(value, 0, sizeof(*value));
}

mr_status mr_value_clone(mr_value *out, const mr_value *source)
{
    if (out == NULL || source == NULL || out->type != MR_VALUE_NONE) {
        return MR_ERR_INVALID;
    }

    switch (source->type) {
    case MR_VALUE_NONE:
        return MR_OK;
    case MR_VALUE_STRING:
        return mr_value_init_string(out, source->as.string.data, source->as.string.length);
    case MR_VALUE_INTEGER:
    case MR_VALUE_LIST:
        return MR_ERR_TYPE;
    }
    return MR_ERR_TYPE;
}
