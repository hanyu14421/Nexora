/* Service lifecycle state machine.
 *
 * One place owns the legal state transitions. Every subsystem (scheduler,
 * supervisor, CLI) asks this module instead of inventing its own flags.
 */
#ifndef NEXORA_SERVICE_STATE_H
#define NEXORA_SERVICE_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_SERVICE_STOPPED = 0,
    NX_SERVICE_STARTING,
    NX_SERVICE_RUNNING,
    NX_SERVICE_STOPPING,
    NX_SERVICE_FAILED
} nx_service_state;

const char *nx_service_state_name(nx_service_state state);

/* Dinit-style target state. The current state says what the service is doing
 * now; the target says what the last accepted request wants it to become.
 * They differ only during an opposite request (for example STOPPING with a
 * queued start). NONE means no request has been accepted yet. */
typedef enum {
    NX_TARGET_NONE = 0,
    NX_TARGET_STARTED,
    NX_TARGET_STOPPED
} nx_service_target;

const char *nx_service_target_name(nx_service_target target);

/* Legal transitions:
 *   STOPPED  -> STARTING | FAILED (dependency failure before first start)
 *   STARTING -> RUNNING | STOPPED | FAILED
 *   RUNNING  -> STOPPING | FAILED | STOPPED (clean exit without restart)
 *   STOPPING -> STOPPED | FAILED
 *   FAILED   -> STARTING | STOPPED | STOPPING (explicit teardown)
 * Anything else is rejected, including self-transitions.
 */
bool nx_service_transition_allowed(nx_service_state from, nx_service_state to);

/* True while a process may still be alive (STARTING/RUNNING/STOPPING). */
bool nx_service_state_is_active(nx_service_state state);

/* Operational phase derived from the single lifecycle state plus the
 * manager's current operation/cleanup context. It is not a second state
 * machine: phases are recomputed after every legal transition and never
 * authorize a lifecycle transition themselves. */
typedef enum {
    NX_PHASE_INACTIVE = 0,
    NX_PHASE_ACTIVATING,
    NX_PHASE_ACTIVE,
    NX_PHASE_DEACTIVATING,
    NX_PHASE_RELOADING,
    NX_PHASE_CLEANUP,
    NX_PHASE_FAILED
} nx_service_phase;

const char *nx_service_phase_name(nx_service_phase phase);

#define NX_LIFECYCLE_REASON_MAX 128

/* Opaque storage for the only mutable lifecycle record. The layout lives in
 * state.c; callers get state/time/reason through accessors, so assigning a
 * state field outside the engine is a compile error rather than a convention. */
#define NX_LIFECYCLE_STORAGE 160
typedef union {
    unsigned char bytes[NX_LIFECYCLE_STORAGE];
    uint64_t align;
} nx_lifecycle;

void nx_lifecycle_init(nx_lifecycle *life, nx_service_state initial, uint64_t now_ms,
                       const char *reason);
bool nx_lifecycle_transition(nx_lifecycle *life, nx_service_state to, uint64_t now_ms,
                             const char *reason);
void nx_lifecycle_note(nx_lifecycle *life, const char *reason);
bool nx_lifecycle_is(const nx_lifecycle *life, nx_service_state state);
nx_service_state nx_lifecycle_state(const nx_lifecycle *life);
uint64_t nx_lifecycle_since(const nx_lifecycle *life);
bool nx_lifecycle_reason(const nx_lifecycle *life, char *out, size_t cap);
nx_service_target nx_lifecycle_target(const nx_lifecycle *life);
void nx_lifecycle_set_target(nx_lifecycle *life, nx_service_target target);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_SERVICE_STATE_H */
