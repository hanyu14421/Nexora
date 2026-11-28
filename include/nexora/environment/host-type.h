/* Host / non-container classification.
 *
 * A negative container result is NOT by itself proof of a host: Nexora also
 * requires positively observable host traits (readable /proc/1, a single
 * visible PID namespace level, root cgroup, non-container root mount). When
 * those traits cannot be observed the answer is UNKNOWN, never HOST. */
#ifndef NEXORA_ENVIRONMENT_HOST_TYPE_H
#define NEXORA_ENVIRONMENT_HOST_TYPE_H

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"
#include "nexora/environment/container.h"
#include "nexora/environment/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    nx_execution_environment environment;
    nx_status status;
    nx_confidence confidence;
    nx_evidence_list evidence;
} nx_host_type_info;

void nx_host_type_info_init(nx_host_type_info *info);

/* Pure classification; evidence is appended to info->evidence. */
void nx_host_type_classify(const nx_container_signals *signals, const nx_container_info *container,
                           nx_host_type_info *info);

nx_error nx_host_type_detect(const char *root, nx_host_type_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_HOST_TYPE_H */
