#include "nexora/core/policy.h"

#include <stddef.h>

const char *nx_core_run_mode_name(nx_core_run_mode mode)
{
    switch (mode) {
    case NX_CORE_MODE_HOST_SERVICE_MANAGER:
        return "host-service-manager";
    case NX_CORE_MODE_CONTAINER_SERVICE_MANAGER:
        return "container-service-manager";
    case NX_CORE_MODE_DEGRADED:
        return "degraded";
    case NX_CORE_MODE_UNKNOWN:
    default:
        return "unknown";
    }
}

const char *nx_core_capability_name(nx_core_capability capability)
{
    switch (capability) {
    case NX_CORE_CAPABILITY_SERVICE_SUPERVISION:
        return "service-supervision";
    case NX_CORE_CAPABILITY_CGROUP_CONTROL:
        return "cgroup-control";
    case NX_CORE_CAPABILITY_PID1_SEMANTICS:
        return "pid1-semantics";
    case NX_CORE_CAPABILITY_SIGNAL_FORWARDING:
        return "signal-forwarding";
    case NX_CORE_CAPABILITY_NAMESPACE_CONTROL:
        return "namespace-control";
    case NX_CORE_CAPABILITY_COUNT:
    default:
        return "invalid";
    }
}

const char *nx_core_decision_name(nx_core_decision decision)
{
    switch (decision) {
    case NX_CORE_DECISION_ALLOW:
        return "allow";
    case NX_CORE_DECISION_DENY:
        return "deny";
    case NX_CORE_DECISION_UNSURE:
    default:
        return "unsure";
    }
}

nx_core_run_mode nx_core_policy_run_mode(const nx_core_env *env)
{
    if (env == NULL || nx_core_env_snapshot_status(env) != NX_STATUS_DETECTED ||
        nx_core_env_is_stale(env)) {
        return NX_CORE_MODE_DEGRADED;
    }
    if (nx_core_env_is_host(env)) {
        return NX_CORE_MODE_HOST_SERVICE_MANAGER;
    }
    if (nx_core_env_in_container(env)) {
        return NX_CORE_MODE_CONTAINER_SERVICE_MANAGER;
    }
    return NX_CORE_MODE_DEGRADED;
}

nx_core_decision nx_core_policy_decide(const nx_core_env *env, nx_core_capability capability)
{
    if (env == NULL) {
        return NX_CORE_DECISION_UNSURE;
    }
    switch (capability) {
    case NX_CORE_CAPABILITY_SERVICE_SUPERVISION: {
        nx_core_run_mode mode = nx_core_policy_run_mode(env);
        if (mode == NX_CORE_MODE_HOST_SERVICE_MANAGER ||
            mode == NX_CORE_MODE_CONTAINER_SERVICE_MANAGER) {
            return NX_CORE_DECISION_ALLOW;
        }
        /* The core may still supervise services with a degraded environment,
         * but the capability itself is unverified. It must not be treated as a
         * lifecycle change. */
        return NX_CORE_DECISION_UNSURE;
    }
    case NX_CORE_CAPABILITY_CGROUP_CONTROL: {
        nx_status status = nx_core_env_probe_status(env, NX_CORE_PROBE_CGROUP);
        if (nx_core_env_snapshot_status(env) != NX_STATUS_DETECTED ||
            nx_core_env_is_stale(env)) {
            return NX_CORE_DECISION_UNSURE;
        }
        switch (status) {
        case NX_STATUS_DETECTED:
            /* DETECTED only proves that membership metadata answered. It is
             * not proof that create/attach/kill/cleanup works in this
             * hierarchy, and v1 runtime is unsupported. Keep this UNSURE
             * until an operation-level backend probe exists. */
            return NX_CORE_DECISION_UNSURE;
        case NX_STATUS_NOT_DETECTED:
        case NX_STATUS_ERROR:
            return NX_CORE_DECISION_DENY;
        case NX_STATUS_INACCESSIBLE:
        case NX_STATUS_UNKNOWN:
        default:
            return NX_CORE_DECISION_UNSURE;
        }
    }
    case NX_CORE_CAPABILITY_PID1_SEMANTICS:
    case NX_CORE_CAPABILITY_SIGNAL_FORWARDING:
    case NX_CORE_CAPABILITY_NAMESPACE_CONTROL:
        /* Reserved / unimplemented in this phase: never grant, regardless of
         * what the environment claims. */
        return NX_CORE_DECISION_DENY;
    case NX_CORE_CAPABILITY_COUNT:
    default:
        return NX_CORE_DECISION_UNSURE;
    }
}

nx_core_decision nx_core_policy_pid1_mode(void)
{
    return NX_CORE_DECISION_DENY;
}
