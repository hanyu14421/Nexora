/* Nexora - shared vocabularies for environment detection. */
#ifndef NEXORA_ENVIRONMENT_TYPES_H
#define NEXORA_ENVIRONMENT_TYPES_H

#include <stdbool.h>

#include "nexora/common/status.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Top level execution environment. Virtual machines are deliberately folded
 * into HOST: Nexora does not detect or distinguish virtualization types. */
typedef enum {
    NX_EXECUTION_UNKNOWN = 0,
    NX_EXECUTION_HOST = 1,      /* host / non-container, including VMs */
    NX_EXECUTION_CONTAINER = 2  /* confirmed container execution */
} nx_execution_environment;

typedef enum {
    NX_CONTAINER_NONE = 0,      /* confirmed not in a container */
    NX_CONTAINER_UNKNOWN = 1,   /* container-like, runtime not identified */
    NX_CONTAINER_DOCKER = 2,
    NX_CONTAINER_PODMAN = 3,
    NX_CONTAINER_LXC = 4,
    NX_CONTAINER_LXD = 5,
    NX_CONTAINER_SYSTEMD_NSPAWN = 6,
    NX_CONTAINER_OPENVZ = 7,
    NX_CONTAINER_OTHER = 8
} nx_container_type;

typedef enum {
    NX_RUNTIME_NONE = 0,
    NX_RUNTIME_UNKNOWN = 1,
    NX_RUNTIME_DOCKER = 2,
    NX_RUNTIME_PODMAN = 3,
    NX_RUNTIME_CONTAINERD = 4,
    NX_RUNTIME_CRIO = 5,
    NX_RUNTIME_LXC = 6,
    NX_RUNTIME_LXD = 7,
    NX_RUNTIME_SYSTEMD_NSPAWN = 8,
    NX_RUNTIME_OTHER = 9
} nx_container_runtime;

typedef enum {
    NX_ORCHESTRATION_NONE = 0,
    NX_ORCHESTRATION_UNKNOWN = 1,
    NX_ORCHESTRATION_KUBERNETES = 2
} nx_orchestration;

const char *nx_execution_environment_name(nx_execution_environment environment);
const char *nx_container_type_name(nx_container_type type);
const char *nx_container_runtime_name(nx_container_runtime runtime);
const char *nx_orchestration_name(nx_orchestration orchestration);

/* Map a runtime token (from container=, cgroup paths or mount paths) onto
 * the container and runtime vocabularies. */
nx_container_type nx_container_type_from_token(const char *token);
nx_container_runtime nx_container_runtime_from_token(const char *token);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_TYPES_H */
