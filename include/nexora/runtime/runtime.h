/* Unified runtime: one event loop owns the Service Manager, socket listeners,
 * timers, the structured log and the control socket.
 *
 * Socket readiness and timer expiry still end in the same manager entry
 * points as CLI/IPC starts. The runtime never spawns or signals a process
 * itself; it only translates external readiness into manager requests, which
 * keeps one lifecycle owner and one dependency scheduler.
 */
#ifndef NEXORA_RUNTIME_RUNTIME_H
#define NEXORA_RUNTIME_RUNTIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nexora/activation/socket.h"
#include "nexora/runtime/ipc.h"
#include "nexora/service/event.h"
#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_RUNTIME_PATH_MAX 512

/* Dinit-compatible recovery choice callback. It is called once per failed
 * boot transaction when interactive recovery is enabled. Return 'e' for
 * recovery, 'r' for reboot, 'p' for poweroff, 'h' for halt, or 0 to use the
 * non-interactive fallback (recovery when configured, otherwise poweroff).
 * It may block while the console is being read, but must return
 * NX_RECOVERY_PROMPT_ABORTED when a lifecycle signal becomes pending. */
#define NX_RECOVERY_PROMPT_ABORTED (-1)
typedef int (*nx_recovery_prompt_fn)(void *ctx, const char *reason, bool recovery_available);

typedef struct {
    nx_manager manager;
    nx_activation activation;
    nx_event_loop *event_loop;
    nx_event_source *timer_source;
    nx_activation_request pending_activation;
    bool pending_activation_valid;
    nx_timers timers;
    nx_event_bus events;      /* retained for IPC subscribers */
    nx_event_bus log_events;  /* drained by the log sink */
    nx_log_sink log;
    nx_ipc_server ipc;
    nx_unit_diag last_diag;
    char last_error[256];

    char unit_dir[NX_RUNTIME_PATH_MAX];
    char state_dir[NX_RUNTIME_PATH_MAX];
    char control_path[NX_RUNTIME_PATH_MAX];
    char log_path[NX_RUNTIME_PATH_MAX];

    nx_service_state last_state[NX_UNIT_MAX];
    bool have_last_state[NX_UNIT_MAX];

    bool loaded;
    bool started;
    bool stopping;
    bool shutdown_requested;
    char shutdown_action[16];

    /* Boot transaction and Dinit-style recovery fallback. A boot unit is
     * started explicitly after nx_runtime_start(); a terminal failure before
     * it reaches RUNNING, or a later FAILED, switches to the recovery service.
     * Recovery is only an entry point into a configured service, never an
     * implicit shell. */
    bool boot_requested;
    bool boot_reached_running;
    bool boot_failed;
    bool recovery_requested;
    bool recovery_active;
    bool recovery_attempted;
    bool recovery_reached_running;
    bool recovery_done;
    bool recovery_unsupported;
    bool recovery_prompted;
    nx_recovery_prompt_fn recovery_prompt;
    void *recovery_prompt_ctx;
    char boot_unit[NX_UNIT_NAME_MAX];
    char recovery_unit[NX_UNIT_NAME_MAX];
    char recovery_reason[128];
    uint64_t boot_start_deadline_ms;
    unsigned socket_activations;
    unsigned timer_fires;
    unsigned duplicate_suppressed;
    /* Listeners stay paused per service while the unit accepted for that
     * activation is still starting; otherwise another connection would be
     * accepted and dropped before the service can consume it. The set form
     * keeps an unrelated slow unit from blocking every other listener. */
    char activation_rearm_services[NX_SOCKET_UNIT_MAX][NX_UNIT_NAME_MAX];
    unsigned activation_rearm_count;
} nx_runtime;

/* Initial construction only. Do not call on a loaded/started runtime;
 * use nx_runtime_stop() and nx_runtime_close() before loading a new lifetime. */
void nx_runtime_init(nx_runtime *runtime);

/* Parse Service, Socket and Timer units, validate that every Socket/Timer
 * points at a loaded service, and configure the log/control paths. A second
 * load on an existing runtime is rejected; close the previous lifetime first. */
nx_error nx_runtime_load(nx_runtime *runtime, const char *unit_dir, const char *state_dir,
                         const char *log_path, const char *control_path);

/* Bind listeners, start timers and enter the control socket. */
nx_error nx_runtime_start(nx_runtime *runtime);

/* Transactionally reload the .socket snapshot in `unit_dir` while every other
 * runtime component keeps running. Unchanged listeners keep their fd, new or
 * reconfigured listeners are bound before the old set is closed, and any
 * failure leaves the previous listener set serving. The dependency graph of
 * already-registered prepared nodes is not rewritten by this call; dependency
 * edits take effect on the next runtime lifetime. */
nx_error nx_runtime_reload_sockets(nx_runtime *runtime);

/* One non-blocking turn; sleeps at most `timeout_ms` when nothing is ready. */
nx_error nx_runtime_step(nx_runtime *runtime, unsigned timeout_ms);
unsigned nx_runtime_poll(nx_runtime *runtime, unsigned timeout_ms);

/* Configure the boot transaction. `boot` may be NULL/empty (no boot target);
 * `recovery` may be NULL/empty (boot failure falls back to a bounded
 * shutdown). Both names must resolve to loaded Service units and must differ.
 * Call after nx_runtime_load() and before nx_runtime_start_boot(). */
nx_error nx_runtime_configure_boot(nx_runtime *runtime, const char *boot,
                                   const char *recovery);

/* Start the configured boot unit through the normal async manager path. Does
 * nothing when no boot unit is configured. A failed request enters recovery
 * on the next poll rather than blocking here. */
nx_error nx_runtime_start_boot(nx_runtime *runtime);

/* Ask the runtime to enter its configured recovery service. This is the
 * manual/control-plane half of the Dinit model; boot failure uses the same
 * transition internally. It only records a request; the next poll performs
 * the stop/start transaction. Returns NX_ERR_UNSUPPORTED without a recovery
 * unit. */
nx_error nx_runtime_request_recovery(nx_runtime *runtime, const char *reason);
/* Install the interactive recovery prompt. Passing NULL restores automatic
 * recovery; the callback is only consulted when recovery is configured. */
void nx_runtime_set_recovery_prompt(nx_runtime *runtime, nx_recovery_prompt_fn prompt,
                                    void *ctx);
bool nx_runtime_recovery_active(const nx_runtime *runtime);
const char *nx_runtime_recovery_reason(const nx_runtime *runtime);

/* Request an orderly stop from the control plane. `action` is
 * poweroff|reboot|halt (NULL/empty means poweroff); the final reboot is only
 * performed by the PID 1 entry point. Returns NX_ERR_CONFLICT when a stop is
 * already requested or in progress. */
nx_error nx_runtime_request_shutdown(nx_runtime *runtime, const char *action);

/* Stop accepting new activations, then stop every service. */
nx_error nx_runtime_stop(nx_runtime *runtime);
void nx_runtime_close(nx_runtime *runtime);

void nx_runtime_set_log_filter(nx_runtime *runtime, nx_log_level min_level,
                               const char *unit_filter, const char *module_filter);
size_t nx_runtime_service_count(const nx_runtime *runtime);
const char *nx_runtime_error(const nx_runtime *runtime);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_RUNTIME_RUNTIME_H */
