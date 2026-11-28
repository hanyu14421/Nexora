/* Adapter: detection module -> Service Manager core environment facts.
 *
 * The core library does not link this file. Keeping the translation here makes
 * the dependency direction explicit: core <- adapter -> detection. */
#include "nexora/core/environment_default.h"

#include <stddef.h>
#include <stdio.h>

#include "nexora/environment/detect.h"
#include "nexora/pid1/environment.h"

static nx_core_execution nx_map_execution(nx_execution_environment environment)
{
    switch (environment) {
    case NX_EXECUTION_HOST:
        return NX_CORE_EXECUTION_HOST;
    case NX_EXECUTION_CONTAINER:
        return NX_CORE_EXECUTION_CONTAINER;
    case NX_EXECUTION_UNKNOWN:
    default:
        return NX_CORE_EXECUTION_UNKNOWN;
    }
}

static nx_core_pid_scope nx_map_pid_scope(nx_pid_scope scope)
{
    switch (scope) {
    case NX_PID_SCOPE_NOT_PID1:
        return NX_CORE_PID_SCOPE_NOT_PID1;
    case NX_PID_SCOPE_NAMESPACE_INIT:
        return NX_CORE_PID_SCOPE_NAMESPACE_INIT;
    case NX_PID_SCOPE_HOST_INIT:
        return NX_CORE_PID_SCOPE_HOST_INIT;
    case NX_PID_SCOPE_UNKNOWN:
    default:
        return NX_CORE_PID_SCOPE_UNKNOWN;
    }
}

static void nx_map_names(char *dst, size_t cap, const char *name)
{
    if (cap == 0) {
        return;
    }
    if (name == NULL) {
        dst[0] = '\0';
        return;
    }
    (void)snprintf(dst, cap, "%.*s", (int)(cap - 1u), name);
}

static nx_error nx_sample_environment(void *user, nx_core_env_facts *out)
{
    nx_environment detected;
    nx_pid1_identity identity;
    nx_error err;

    (void)user;
    if (out == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    err = nx_environment_detect(&detected, NULL);
    if (err != NX_OK) {
        return err;
    }

    out->execution = nx_map_execution(detected.host.environment);
    out->execution_status = detected.host.status;
    out->confidence = detected.host.confidence;
    out->partial = detected.partial;

    nx_map_names(out->container_type, sizeof(out->container_type),
                 nx_container_type_name(detected.container.type));
    out->container_status = detected.container.status;

    nx_map_names(out->runtime, sizeof(out->runtime),
                 nx_container_runtime_name(detected.runtime.runtime));
    out->runtime_status = detected.runtime.runtime_status;

    nx_map_names(out->orchestration, sizeof(out->orchestration),
                 nx_orchestration_name(detected.runtime.orchestration));
    out->orchestration_status = detected.runtime.orchestration_status;

    if (nx_pid1_identity_detect(NULL, &detected, &identity) == NX_OK) {
        out->pid_scope = nx_map_pid_scope(identity.scope);
        out->pid_scope_status = identity.status;
        out->host_pid1_observable = identity.host_pid1_observable;
    } else {
        out->pid_scope = NX_CORE_PID_SCOPE_UNKNOWN;
        out->pid_scope_status = NX_STATUS_ERROR;
        out->host_pid1_observable = false;
    }

    out->namespace_status = detected.namespaces.status;
    out->cgroup_status = detected.cgroup.status;
    out->capability_status = detected.capabilities.status;
    return NX_OK;
}

static const nx_core_env_provider NX_DEFAULT_PROVIDER = {
    "nexora-detect",
    NULL,
    nx_sample_environment,
};

const nx_core_env_provider *nx_core_env_provider_default(void)
{
    return &NX_DEFAULT_PROVIDER;
}
