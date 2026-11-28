#include "nexora/common/error.h"

const char *nx_error_name(nx_error error)
{
    switch (error) {
    case NX_OK:
        return "ok";
    case NX_ERR_INVALID_ARGUMENT:
        return "invalid-argument";
    case NX_ERR_NOT_FOUND:
        return "not-found";
    case NX_ERR_PERMISSION:
        return "permission-denied";
    case NX_ERR_IO:
        return "io-error";
    case NX_ERR_PARSE:
        return "parse-error";
    case NX_ERR_OVERFLOW:
        return "buffer-overflow";
    case NX_ERR_UNSUPPORTED:
        return "unsupported";
    case NX_ERR_CONFLICT:
        return "conflict";
    case NX_ERR_CYCLE:
        return "dependency-cycle";
    case NX_ERR_TIMEOUT:
        return "timeout";
    case NX_ERR_INTERNAL:
        return "internal-error";
    default:
        return "unknown-error";
    }
}

nx_status nx_status_from_error(nx_error error)
{
    switch (error) {
    case NX_OK:
        return NX_STATUS_DETECTED;
    case NX_ERR_NOT_FOUND:
        return NX_STATUS_NOT_DETECTED;
    case NX_ERR_PERMISSION:
        return NX_STATUS_INACCESSIBLE;
    case NX_ERR_INVALID_ARGUMENT:
    case NX_ERR_IO:
    case NX_ERR_PARSE:
    case NX_ERR_OVERFLOW:
    case NX_ERR_UNSUPPORTED:
    case NX_ERR_CONFLICT:
    case NX_ERR_CYCLE:
    case NX_ERR_TIMEOUT:
    case NX_ERR_INTERNAL:
    default:
        return NX_STATUS_ERROR;
    }
}
