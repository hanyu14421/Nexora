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

typedef struct {
    nx_manager manager;
    nx_activation activation;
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

void nx_runtime_init(nx_runtime *runtime);

/* Parse Service, Socket and Timer units, validate that every Socket/Timer
 * points at a loaded service, and configure the log/control paths. */
nx_error nx_runtime_load(nx_runtime *runtime, const char *unit_dir, const char *state_dir,
                         const char *log_path, const char *control_path);

/* Bind listeners, start timers and enter the control socket. */
nx_error nx_runtime_start(nx_runtime *runtime);

/* One non-blocking turn; sleeps at most `timeout_ms` when nothing is ready. */
nx_error nx_runtime_step(nx_runtime *runtime, unsigned timeout_ms);
unsigned nx_runtime_poll(nx_runtime *runtime, unsigned timeout_ms);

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
