/* Init identification.
 *
 * Inside a container the visible PID 1 is the container's init (or a
 * supervisor such as tini/dumb-init). It is never reported as a host init;
 * the host init is simply unobservable from inside the container. */
#ifndef NEXORA_ENVIRONMENT_INIT_H
#define NEXORA_ENVIRONMENT_INIT_H

#include <stdbool.h>

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"
#include "nexora/environment/container.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_INIT_NAME_MAX 64
#define NX_INIT_EXE_MAX 256

typedef struct {
    nx_status status;
    char name[NX_INIT_NAME_MAX];
    char exe[NX_INIT_EXE_MAX];
    bool is_host_init;      /* a normal system init, and we are not contained */
    bool is_container_agent;/* tini / dumb-init / catatonit / pause style */
    nx_confidence confidence;
    nx_evidence_list evidence;
} nx_init_info;

void nx_init_info_init(nx_init_info *info);
nx_error nx_init_detect(const char *root, const nx_container_info *container,
                       nx_init_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_INIT_H */
