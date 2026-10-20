#include "common/status.h"

const char *mr_status_string(mr_status status)
{
    switch (status) {
    case MR_OK:
        return "ok";
    case MR_ERR_NOMEM:
        return "out of memory";
    case MR_ERR_NOT_FOUND:
        return "not found";
    case MR_ERR_TYPE:
        return "wrong type";
    case MR_ERR_INVALID:
        return "invalid argument";
    case MR_ERR_LIMIT:
        return "limit exceeded";
    case MR_ERR_IO:
        return "io error";
    case MR_ERR_CORRUPT:
        return "corrupt data";
    }
    return "unknown status";
}
