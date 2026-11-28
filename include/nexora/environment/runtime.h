/* Container runtime and orchestration identification.
 *
 * Runtime hints are collected from several independent places because every
 * single one of them can be stale or forged. Kubernetes is reported as
 * orchestration only, never as a container runtime. */
#ifndef NEXORA_ENVIRONMENT_RUNTIME_H
#define NEXORA_ENVIRONMENT_RUNTIME_H

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"
#include "nexora/environment/cgroup.h"
#include "nexora/environment/container.h"
#include "nexora/environment/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    nx_container_runtime runtime;
    nx_status runtime_status;
    nx_confidence runtime_confidence;
    nx_orchestration orchestration;
    nx_status orchestration_status;
    nx_evidence_list evidence;
} nx_runtime_info;

void nx_runtime_info_init(nx_runtime_info *info);

nx_error nx_runtime_detect(const char *root, const nx_container_signals *signals,
                           const nx_cgroup_info *cgroup, nx_runtime_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_RUNTIME_H */
