/* Service Manager core view of the execution environment.
 *
 * The core consumes environment facts through this interface only. It never
 * includes detection headers, never reads /proc itself and never links the
 * detection library. The detection-backed provider is a separate adapter
 * (`nexora/core/environment_default.h`), so alternative providers (tests,
 * future backends) can be substituted without touching the core.
 *
 * Safety model:
 *  - every fact carries an explicit nx_status; UNKNOWN / INACCESSIBLE / ERROR
 *    are preserved verbatim;
 *  - HOST is only exposed when the provider reported DETECTED and the status
 *    survived validation; a failed or partial sample can never become HOST;
 *  - the view owns all of its data (fixed inline buffers, no borrowed
 *    pointers), so the caller may keep it after the provider returns.
 */
#ifndef NEXORA_CORE_ENVIRONMENT_H
#define NEXORA_CORE_ENVIRONMENT_H

#include <stdbool.h>

#include "nexora/common/error.h"
#include "nexora/common/status.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_CORE_ENV_NAME_MAX 32
#define NX_CORE_ENV_REASON_MAX 128

typedef enum {
    NX_CORE_EXECUTION_UNKNOWN = 0,
    NX_CORE_EXECUTION_HOST,      /* host / non-container, includes VMs */
    NX_CORE_EXECUTION_CONTAINER
} nx_core_execution;

typedef enum {
    NX_CORE_PID_SCOPE_UNKNOWN = 0,
    NX_CORE_PID_SCOPE_NOT_PID1,
    NX_CORE_PID_SCOPE_NAMESPACE_INIT,
    NX_CORE_PID_SCOPE_HOST_INIT
} nx_core_pid_scope;

typedef enum {
    NX_CORE_PROBE_EXECUTION = 0,
    NX_CORE_PROBE_CONTAINER,
    NX_CORE_PROBE_RUNTIME,
    NX_CORE_PROBE_NAMESPACE,
    NX_CORE_PROBE_CGROUP,
    NX_CORE_PROBE_PID_SCOPE,
    NX_CORE_PROBE_CAPABILITIES,
    NX_CORE_PROBE_COUNT
} nx_core_probe;

/* Provider output. All strings are inline fixed buffers owned by whoever
 * holds the struct; providers must respect the sizes and NUL terminate. */
typedef struct {
    nx_core_execution execution;
    nx_status execution_status;
    nx_confidence confidence;
    bool partial;

    char container_type[NX_CORE_ENV_NAME_MAX];
    nx_status container_status;

    char runtime[NX_CORE_ENV_NAME_MAX];
    nx_status runtime_status;

    char orchestration[NX_CORE_ENV_NAME_MAX];
    nx_status orchestration_status;

    nx_core_pid_scope pid_scope;
    nx_status pid_scope_status;
    bool host_pid1_observable;

    nx_status namespace_status;
    nx_status cgroup_status;
    nx_status capability_status;
} nx_core_env_facts;

/* Snapshot held by the core. Self contained: no pointers into provider data. */
typedef struct {
    nx_core_env_facts facts;
    nx_status snapshot_status; /* DETECTED fresh, UNKNOWN stale, INACCESSIBLE
                                * never built, ERROR sample failed */
    bool stale;                /* a previous successful sample exists, but the
                                * latest sample failed; facts are diagnostics */
    bool has_sample;           /* a successful sample has ever been accepted */
    char provider[NX_CORE_ENV_NAME_MAX];
    char reason[NX_CORE_ENV_REASON_MAX];
} nx_core_env;

/* Provider contract. `sample` must fill all fields of *out, starting from a
 * known state; it must return NX_OK only when the facts are usable. Any error
 * is treated as "no fresh information" and never as a host claim. */
typedef struct nx_core_env_provider {
    const char *name;
    void *user;
    nx_error (*sample)(void *user, nx_core_env_facts *out);
} nx_core_env_provider;

/* Fill with the safe baseline: UNKNOWN execution, all statuses UNKNOWN. */
void nx_core_env_facts_init(nx_core_env_facts *facts);

/* Prepare an empty view: snapshot INACCESSIBLE, execution UNKNOWN. */
void nx_core_env_init(nx_core_env *env);

/* Build a snapshot from a provider. A NULL provider yields
 * NX_ERR_INVALID_ARGUMENT and leaves an UNKNOWN view; no host claim is made.
 * Validation downgrades impossible combinations (e.g. HOST without DETECTED,
 * HOST_INIT while the host PID 1 is not observable). */
nx_error nx_core_env_build(nx_core_env *env, const nx_core_env_provider *provider);

/* Re-sample. On failure with a previously accepted sample, the old facts are
 * retained for diagnostics only, marked stale, and the snapshot becomes
 * UNKNOWN; a failure before any successful sample leaves ERROR/INACCESSIBLE and
 * never sets stale. An invalid provider argument is rejected without touching
 * the snapshot. No failure path can upgrade to HOST. */
nx_error nx_core_env_refresh(nx_core_env *env, const nx_core_env_provider *provider);

/* Queries. All accept NULL and answer conservatively. */
nx_core_execution nx_core_env_execution(const nx_core_env *env);
bool nx_core_env_is_host(const nx_core_env *env);
bool nx_core_env_in_container(const nx_core_env *env);
nx_core_pid_scope nx_core_env_pid_scope(const nx_core_env *env);
nx_status nx_core_env_snapshot_status(const nx_core_env *env);

/* Current probe status for policy decisions: UNKNOWN unless a fresh snapshot
 * exists. DETECTED here means "this probe answered", not "all probes are
 * usable"; combine with nx_core_env_is_partial() for completeness. */
nx_status nx_core_env_probe_status(const nx_core_env *env, nx_core_probe probe);

/* Diagnostic accessor: returns the last accepted probe status even when the
 * snapshot is stale or absent. Must never be used for capability decisions. */
nx_status nx_core_env_probe_status_raw(const nx_core_env *env, nx_core_probe probe);
bool nx_core_env_is_partial(const nx_core_env *env);
bool nx_core_env_is_stale(const nx_core_env *env);
bool nx_core_env_has_sample(const nx_core_env *env);

const char *nx_core_env_container_type(const nx_core_env *env);
const char *nx_core_env_runtime(const nx_core_env *env);
const char *nx_core_env_orchestration(const nx_core_env *env);
const char *nx_core_env_provider_name(const nx_core_env *env);
const char *nx_core_env_reason(const nx_core_env *env);

const char *nx_core_execution_name(nx_core_execution execution);
const char *nx_core_pid_scope_name(nx_core_pid_scope scope);
const char *nx_core_probe_name(nx_core_probe probe);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_CORE_ENVIRONMENT_H */
