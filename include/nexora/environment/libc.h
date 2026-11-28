/* C library identification. Compile time macros are used for the type, and
 * runtime loader inspection only corroborates musl; the distribution name is
 * never used as evidence for libc identity. */
#ifndef NEXORA_ENVIRONMENT_LIBC_H
#define NEXORA_ENVIRONMENT_LIBC_H

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_LIBC_UNKNOWN = 0,
    NX_LIBC_GLIBC,
    NX_LIBC_MUSL,
    NX_LIBC_OTHER
} nx_libc_type;

typedef struct {
    nx_libc_type type;
    char version[32];
    nx_status status;
    nx_confidence confidence;
    nx_evidence_list evidence;
} nx_libc_info;

const char *nx_libc_type_name(nx_libc_type type);
nx_error nx_libc_detect(const char *root, nx_libc_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_LIBC_H */
