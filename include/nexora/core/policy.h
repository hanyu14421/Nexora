/* Capability and run-policy decisions derived from the environment view.
 *
 * IMPORTANT: these decisions describe *what the environment can support*. They
 * never start, stop, restart or reorder services. Service lifecycle semantics
 * stay exactly the same regardless of environment detection results; only
 * optional capabilities are gated.
 */
#ifndef NEXORA_CORE_POLICY_H
#define NEXORA_CORE_POLICY_H

#include "nexora/core/environment.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_CORE_MODE_UNKNOWN = 0,
    NX_CORE_MODE_HOST_SERVICE_MANAGER,
    NX_CORE_MODE_CONTAINER_SERVICE_MANAGER,
    NX_CORE_MODE_DEGRADED /* environment not confirmed, core still runs */
} nx_core_run_mode;

typedef enum {
    NX_CORE_CAPABILITY_SERVICE_SUPERVISION = 0,
    NX_CORE_CAPABILITY_CGROUP_CONTROL,
    NX_CORE_CAPABILITY_PID1_SEMANTICS,   /* reserved, never granted now */
    NX_CORE_CAPABILITY_SIGNAL_FORWARDING,/* reserved */
    NX_CORE_CAPABILITY_NAMESPACE_CONTROL,/* not implemented */
    NX_CORE_CAPABILITY_COUNT
} nx_core_capability;

typedef enum {
    NX_CORE_DECISION_UNSURE = 0, /* cannot tell: gather more evidence */
    NX_CORE_DECISION_ALLOW,
    NX_CORE_DECISION_DENY
} nx_core_decision;

const char *nx_core_run_mode_name(nx_core_run_mode mode);
const char *nx_core_capability_name(nx_core_capability capability);
const char *nx_core_decision_name(nx_core_decision decision);

nx_core_run_mode nx_core_policy_run_mode(const nx_core_env *env);

/* Pure function of the snapshot; no side effects, no service actions. */
nx_core_decision nx_core_policy_decide(const nx_core_env *env, nx_core_capability capability);

/* PID 1 mode is out of scope for this phase and always unavailable. */
nx_core_decision nx_core_policy_pid1_mode(void);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_CORE_POLICY_H */
