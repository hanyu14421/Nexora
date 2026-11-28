/* Kernel identity from uname(2). Release strings are not parsed into a
 * version unless they are well formed; anything else stays UNKNOWN. */
#ifndef NEXORA_ENVIRONMENT_KERNEL_H
#define NEXORA_ENVIRONMENT_KERNEL_H

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char release[128];
    char version[192];
    char machine[65];
    unsigned major;
    unsigned minor;
    unsigned patch;
    bool parsed_version;
    nx_status status;
    nx_evidence_list evidence;
} nx_kernel_info;

void nx_kernel_info_init(nx_kernel_info *info);
nx_error nx_kernel_detect(nx_kernel_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_KERNEL_H */
