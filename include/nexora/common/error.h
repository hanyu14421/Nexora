/* Nexora - error codes for internal and public entry points. */
#ifndef NEXORA_COMMON_ERROR_H
#define NEXORA_COMMON_ERROR_H

#include "nexora/common/status.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_OK = 0,
    NX_ERR_INVALID_ARGUMENT,
    NX_ERR_NOT_FOUND,
    NX_ERR_PERMISSION,
    NX_ERR_IO,
    NX_ERR_PARSE,
    NX_ERR_OVERFLOW,
    NX_ERR_UNSUPPORTED,
    NX_ERR_CONFLICT,
    NX_ERR_CYCLE,
    NX_ERR_TIMEOUT,
    NX_ERR_INTERNAL
} nx_error;

const char *nx_error_name(nx_error error);

/* Map an I/O style error onto the status vocabulary used by probes. */
nx_status nx_status_from_error(nx_error error);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_COMMON_ERROR_H */
