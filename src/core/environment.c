#include "nexora/core/environment.h"

#include <stdio.h>
#include <string.h>

#define NX_REASON_DEFAULT "no sample yet"

static void nx_copy_name(char *dst, size_t cap, const char *src)
{
    if (cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    (void)snprintf(dst, cap, "%.*s", (int)(cap - 1u), src);
}

static void nx_force_termination(char *buf, size_t cap)
{
    if (cap > 0) {
        buf[cap - 1u] = '\0';
    }
}

const char *nx_core_execution_name(nx_core_execution execution)
{
    switch (execution) {
    case NX_CORE_EXECUTION_HOST:
        return "host/non-container";
    case NX_CORE_EXECUTION_CONTAINER:
        return "container";
    case NX_CORE_EXECUTION_UNKNOWN:
    default:
        return "unknown";
    }
}

const char *nx_core_pid_scope_name(nx_core_pid_scope scope)
{
    switch (scope) {
    case NX_CORE_PID_SCOPE_NOT_PID1:
        return "not-pid1";
    case NX_CORE_PID_SCOPE_NAMESPACE_INIT:
        return "namespace-init";
    case NX_CORE_PID_SCOPE_HOST_INIT:
        return "host-init";
    case NX_CORE_PID_SCOPE_UNKNOWN:
    default:
        return "unknown";
    }
}

const char *nx_core_probe_name(nx_core_probe probe)
{
    switch (probe) {
    case NX_CORE_PROBE_EXECUTION:
        return "execution";
    case NX_CORE_PROBE_CONTAINER:
        return "container";
    case NX_CORE_PROBE_RUNTIME:
        return "runtime";
    case NX_CORE_PROBE_NAMESPACE:
        return "namespace";
    case NX_CORE_PROBE_CGROUP:
        return "cgroup";
    case NX_CORE_PROBE_PID_SCOPE:
        return "pid-scope";
    case NX_CORE_PROBE_CAPABILITIES:
        return "capabilities";
    case NX_CORE_PROBE_COUNT:
    default:
        return "invalid";
    }
}

void nx_core_env_facts_init(nx_core_env_facts *facts)
{
    if (facts == NULL) {
        return;
    }
    memset(facts, 0, sizeof(*facts));
    facts->execution = NX_CORE_EXECUTION_UNKNOWN;
    facts->execution_status = NX_STATUS_UNKNOWN;
    facts->confidence = NX_CONFIDENCE_NONE;
    facts->partial = true;
    facts->container_status = NX_STATUS_UNKNOWN;
    facts->runtime_status = NX_STATUS_UNKNOWN;
    facts->orchestration_status = NX_STATUS_UNKNOWN;
    facts->pid_scope = NX_CORE_PID_SCOPE_UNKNOWN;
    facts->pid_scope_status = NX_STATUS_UNKNOWN;
    facts->host_pid1_observable = false;
    facts->namespace_status = NX_STATUS_UNKNOWN;
    facts->cgroup_status = NX_STATUS_UNKNOWN;
    facts->capability_status = NX_STATUS_UNKNOWN;
}

void nx_core_env_init(nx_core_env *env)
{
    if (env == NULL) {
        return;
    }
    nx_core_env_facts_init(&env->facts);
    env->snapshot_status = NX_STATUS_INACCESSIBLE;
    env->stale = false;
    env->has_sample = false;
    env->provider[0] = '\0';
    nx_copy_name(env->reason, sizeof(env->reason), NX_REASON_DEFAULT);
}

static bool nx_core_execution_valid(nx_core_execution execution)
{
    return execution == NX_CORE_EXECUTION_UNKNOWN || execution == NX_CORE_EXECUTION_HOST ||
           execution == NX_CORE_EXECUTION_CONTAINER;
}

static bool nx_core_pid_scope_valid(nx_core_pid_scope scope)
{
    return scope == NX_CORE_PID_SCOPE_UNKNOWN || scope == NX_CORE_PID_SCOPE_NOT_PID1 ||
           scope == NX_CORE_PID_SCOPE_NAMESPACE_INIT || scope == NX_CORE_PID_SCOPE_HOST_INIT;
}

static bool nx_core_status_valid(nx_status status)
{
    return status == NX_STATUS_DETECTED || status == NX_STATUS_NOT_DETECTED ||
           status == NX_STATUS_UNKNOWN || status == NX_STATUS_INACCESSIBLE ||
           status == NX_STATUS_ERROR;
}

static bool nx_core_confidence_valid(nx_confidence confidence)
{
    return confidence == NX_CONFIDENCE_NONE || confidence == NX_CONFIDENCE_LOW ||
           confidence == NX_CONFIDENCE_MEDIUM || confidence == NX_CONFIDENCE_HIGH;
}

/* A malformed status cannot prove anything: collapse it to ERROR so the
 * existing downgrade rules apply. */
static nx_status nx_core_status_normalize(nx_status status)
{
    return nx_core_status_valid(status) ? status : NX_STATUS_ERROR;
}

/* Reject impossible or unsafe combinations instead of trusting the provider. */
static void nx_core_env_sanitize(nx_core_env_facts *facts)
{
    nx_force_termination(facts->container_type, sizeof(facts->container_type));
    nx_force_termination(facts->runtime, sizeof(facts->runtime));
    nx_force_termination(facts->orchestration, sizeof(facts->orchestration));

    facts->execution_status = nx_core_status_normalize(facts->execution_status);
    facts->container_status = nx_core_status_normalize(facts->container_status);
    facts->runtime_status = nx_core_status_normalize(facts->runtime_status);
    facts->orchestration_status = nx_core_status_normalize(facts->orchestration_status);
    facts->pid_scope_status = nx_core_status_normalize(facts->pid_scope_status);
    facts->namespace_status = nx_core_status_normalize(facts->namespace_status);
    facts->cgroup_status = nx_core_status_normalize(facts->cgroup_status);
    facts->capability_status = nx_core_status_normalize(facts->capability_status);

    if (!nx_core_execution_valid(facts->execution)) {
        facts->execution = NX_CORE_EXECUTION_UNKNOWN;
        facts->execution_status = NX_STATUS_UNKNOWN;
    }
    if (!nx_core_pid_scope_valid(facts->pid_scope)) {
        facts->pid_scope = NX_CORE_PID_SCOPE_UNKNOWN;
        facts->pid_scope_status = NX_STATUS_UNKNOWN;
    }
    if (!nx_core_confidence_valid(facts->confidence)) {
        facts->confidence = NX_CONFIDENCE_NONE;
    }

    if (facts->execution_status != NX_STATUS_DETECTED) {
        facts->execution = NX_CORE_EXECUTION_UNKNOWN;
    }
    if (facts->execution == NX_CORE_EXECUTION_UNKNOWN) {
        facts->confidence = NX_CONFIDENCE_NONE;
    }
    if (facts->pid_scope_status != NX_STATUS_DETECTED) {
        facts->pid_scope = NX_CORE_PID_SCOPE_UNKNOWN;
    }
    if (facts->pid_scope == NX_CORE_PID_SCOPE_HOST_INIT && !facts->host_pid1_observable) {
        facts->pid_scope = NX_CORE_PID_SCOPE_UNKNOWN;
        facts->pid_scope_status = NX_STATUS_UNKNOWN;
    }
    if (facts->pid_scope == NX_CORE_PID_SCOPE_NAMESPACE_INIT && facts->host_pid1_observable) {
        facts->pid_scope = NX_CORE_PID_SCOPE_UNKNOWN;
        facts->pid_scope_status = NX_STATUS_UNKNOWN;
    }
    /* Host with an isolated PID namespace (or a container running as host init)
     * is contradictory: drop the execution claim instead of guessing. */
    if (facts->execution == NX_CORE_EXECUTION_HOST &&
        facts->pid_scope == NX_CORE_PID_SCOPE_NAMESPACE_INIT) {
        facts->execution = NX_CORE_EXECUTION_UNKNOWN;
        facts->execution_status = NX_STATUS_UNKNOWN;
        facts->pid_scope = NX_CORE_PID_SCOPE_UNKNOWN;
        facts->pid_scope_status = NX_STATUS_UNKNOWN;
    }
    if (facts->execution == NX_CORE_EXECUTION_CONTAINER &&
        facts->pid_scope == NX_CORE_PID_SCOPE_HOST_INIT) {
        facts->execution = NX_CORE_EXECUTION_UNKNOWN;
        facts->execution_status = NX_STATUS_UNKNOWN;
        facts->pid_scope = NX_CORE_PID_SCOPE_UNKNOWN;
        facts->pid_scope_status = NX_STATUS_UNKNOWN;
    }
}

static nx_error nx_core_env_sample(const nx_core_env_provider *provider, nx_core_env_facts *out)
{
    nx_error err;

    if (provider == NULL || provider->sample == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_core_env_facts_init(out);
    err = provider->sample(provider->user, out);
    if (err != NX_OK) {
        nx_core_env_facts_init(out);
        return err;
    }
    nx_core_env_sanitize(out);
    return NX_OK;
}

nx_error nx_core_env_build(nx_core_env *env, const nx_core_env_provider *provider)
{
    nx_core_env_facts facts;
    nx_error err;
    nx_status failure_status;

    if (env == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_core_env_init(env);
    if (provider == NULL || provider->sample == NULL) {
        env->snapshot_status = NX_STATUS_ERROR;
        nx_copy_name(env->reason, sizeof(env->reason),
                     provider == NULL ? "no environment provider configured"
                                      : "provider has no sample callback");
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_copy_name(env->provider, sizeof(env->provider), provider->name);

    err = nx_core_env_sample(provider, &facts);
    if (err != NX_OK) {
        failure_status = nx_status_from_error(err);
        env->snapshot_status = (failure_status == NX_STATUS_NOT_DETECTED)
                                  ? NX_STATUS_INACCESSIBLE
                                  : failure_status;
        if (env->snapshot_status == NX_STATUS_DETECTED) {
            env->snapshot_status = NX_STATUS_ERROR;
        }
        (void)snprintf(env->reason, sizeof(env->reason), "provider sample failed: %s",
                       nx_error_name(err));
        return err;
    }
    env->facts = facts;
    env->snapshot_status = NX_STATUS_DETECTED;
    env->stale = false;
    env->has_sample = true;
    nx_copy_name(env->reason, sizeof(env->reason), "sample accepted");
    return NX_OK;
}

nx_error nx_core_env_refresh(nx_core_env *env, const nx_core_env_provider *provider)
{
    nx_core_env_facts facts;
    nx_error err;

    if (env == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (provider == NULL || provider->sample == NULL) {
        /* Configuration error, not a failed sample: leave the snapshot and its
         * freshness untouched so we neither invent a stale state nor present
         * an unverified sample as current. */
        nx_copy_name(env->reason, sizeof(env->reason), "refresh rejected: invalid provider");
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (provider->name != NULL) {
        nx_copy_name(env->provider, sizeof(env->provider), provider->name);
    }

    err = nx_core_env_sample(provider, &facts);
    if (err != NX_OK) {
        if (env->has_sample) {
            /* Keep the old facts for diagnostics, but mark them stale and
             * lower the snapshot status so is_host()/in_container() return
             * false until a fresh sample succeeds. */
            env->stale = true;
            env->snapshot_status = NX_STATUS_UNKNOWN;
        } else {
            nx_core_env_facts_init(&env->facts);
            env->snapshot_status = nx_status_from_error(err);
            if (env->snapshot_status == NX_STATUS_DETECTED ||
                env->snapshot_status == NX_STATUS_NOT_DETECTED) {
                env->snapshot_status = NX_STATUS_ERROR;
            }
            env->stale = false;
        }
        (void)snprintf(env->reason, sizeof(env->reason), "refresh failed: %s",
                       nx_error_name(err));
        return err;
    }
    env->facts = facts;
    env->snapshot_status = NX_STATUS_DETECTED;
    env->stale = false;
    env->has_sample = true;
    nx_copy_name(env->reason, sizeof(env->reason), "refresh accepted");
    return NX_OK;
}

static bool nx_core_env_fresh(const nx_core_env *env)
{
    return env != NULL && !env->stale && env->snapshot_status == NX_STATUS_DETECTED;
}

nx_core_execution nx_core_env_execution(const nx_core_env *env)
{
    if (!nx_core_env_fresh(env)) {
        return NX_CORE_EXECUTION_UNKNOWN;
    }
    if (env->facts.execution_status != NX_STATUS_DETECTED) {
        return NX_CORE_EXECUTION_UNKNOWN;
    }
    return env->facts.execution;
}

bool nx_core_env_is_host(const nx_core_env *env)
{
    return nx_core_env_execution(env) == NX_CORE_EXECUTION_HOST;
}

bool nx_core_env_in_container(const nx_core_env *env)
{
    return nx_core_env_execution(env) == NX_CORE_EXECUTION_CONTAINER;
}

nx_core_pid_scope nx_core_env_pid_scope(const nx_core_env *env)
{
    if (!nx_core_env_fresh(env) || env->facts.pid_scope_status != NX_STATUS_DETECTED) {
        return NX_CORE_PID_SCOPE_UNKNOWN;
    }
    return env->facts.pid_scope;
}

nx_status nx_core_env_snapshot_status(const nx_core_env *env)
{
    if (env == NULL) {
        return NX_STATUS_INACCESSIBLE;
    }
    return env->snapshot_status;
}

nx_status nx_core_env_probe_status(const nx_core_env *env, nx_core_probe probe)
{
    if (!nx_core_env_fresh(env)) {
        return NX_STATUS_UNKNOWN;
    }
    return nx_core_env_probe_status_raw(env, probe);
}

nx_status nx_core_env_probe_status_raw(const nx_core_env *env, nx_core_probe probe)
{
    if (env == NULL) {
        return NX_STATUS_UNKNOWN;
    }
    switch (probe) {
    case NX_CORE_PROBE_EXECUTION:
        return env->facts.execution_status;
    case NX_CORE_PROBE_CONTAINER:
        return env->facts.container_status;
    case NX_CORE_PROBE_RUNTIME:
        return env->facts.runtime_status;
    case NX_CORE_PROBE_NAMESPACE:
        return env->facts.namespace_status;
    case NX_CORE_PROBE_CGROUP:
        return env->facts.cgroup_status;
    case NX_CORE_PROBE_PID_SCOPE:
        return env->facts.pid_scope_status;
    case NX_CORE_PROBE_CAPABILITIES:
        return env->facts.capability_status;
    case NX_CORE_PROBE_COUNT:
    default:
        return NX_STATUS_UNKNOWN;
    }
}

bool nx_core_env_is_partial(const nx_core_env *env)
{
    return env != NULL && env->facts.partial;
}

bool nx_core_env_is_stale(const nx_core_env *env)
{
    return env != NULL && env->stale;
}

bool nx_core_env_has_sample(const nx_core_env *env)
{
    return env != NULL && env->has_sample;
}

const char *nx_core_env_container_type(const nx_core_env *env)
{
    if (!nx_core_env_fresh(env) || env->facts.container_type[0] == '\0') {
        return "unknown";
    }
    return env->facts.container_type;
}

const char *nx_core_env_runtime(const nx_core_env *env)
{
    if (!nx_core_env_fresh(env) || env->facts.runtime[0] == '\0') {
        return "unknown";
    }
    return env->facts.runtime;
}

const char *nx_core_env_orchestration(const nx_core_env *env)
{
    if (!nx_core_env_fresh(env) || env->facts.orchestration[0] == '\0') {
        return "unknown";
    }
    return env->facts.orchestration;
}

const char *nx_core_env_provider_name(const nx_core_env *env)
{
    if (env == NULL || env->provider[0] == '\0') {
        return "none";
    }
    return env->provider;
}

const char *nx_core_env_reason(const nx_core_env *env)
{
    if (env == NULL || env->reason[0] == '\0') {
        return "unknown";
    }
    return env->reason;
}
