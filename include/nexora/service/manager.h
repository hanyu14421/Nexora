/* Service manager: lifecycle, supervision and dependency-aware scheduling.
 *
 * One manager owns a bounded set of loaded units (NX_UNIT_MAX). It is a
 * normal user-space process, not PID 1: it never installs global signal
 * handlers, reaps unrelated children or assumes it owns the machine.
 */
#ifndef NEXORA_SERVICE_MANAGER_H
#define NEXORA_SERVICE_MANAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nexora/common/activation.h"
#include "nexora/common/error.h"
#include "nexora/config/unit.h"
#include "nexora/log/log.h"
#include "nexora/service/dependency.h"
#include "nexora/service/event.h"
#include "nexora/service/graph.h"
#include "nexora/service/process.h"
#include "nexora/service/state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_SERVICE_FD_MAX 8
#define NX_SERVICE_FDNAME_MAX 48
#define NX_INSTANCE_MAX 8
#define NX_JOB_MAX 8
#define NX_SERVICE_TRANSITION_LOG 16

typedef struct nx_manager nx_manager;

/* Where a start request came from. These bits are shown in status output;
 * explicit_active stays the single ownership decision. */
typedef enum {
    NX_ACTIVATION_EXPLICIT = 1u << 0,
    NX_ACTIVATION_DEPENDENCY = 1u << 1,
    NX_ACTIVATION_SOCKET = 1u << 2,
    NX_ACTIVATION_TIMER = 1u << 3,
    NX_ACTIVATION_RESTART = 1u << 4
} nx_activation_reason;

/* Bounded stdout/stderr capture for one supervised service or transient
 * instance. The manager owns the read end and drains it during poll; the child
 * owns only the write end. Lines become `service-output` records in the
 * structured sink. raw_fd is an optional legacy per-instance text log. */
typedef struct {
    int fd[2];                         /* stdout, stderr read ends; -1 closed */
    int raw_fd;                        /* optional plain-text mirror; -1 none */
    pid_t pid;
    char line[2][NX_LOG_LINE_MAX];
    size_t line_len[2];
    bool discarding[2];
    uint64_t dropped_lines;
} nx_service_output;

/* One queued manager transition. A start job owns a dependency plan and
 * advances one level at a time; a stop job owns a reverse-dependency order.
 * Jobs never wait for a child: nx_manager_poll() advances them, so a scripted
 * STARTING state or a STOPPING process no longer blocks the event loop. */
typedef enum {
    NX_JOB_START = 1,
    NX_JOB_STOP
} nx_job_kind;

typedef struct {
    uint64_t id;
    nx_job_kind kind;
    bool active;
    bool done;
    nx_error result;
    nx_start_plan plan;
    size_t level;
    size_t stop_order[NX_UNIT_MAX];
    size_t stop_count;
    size_t stop_pos;
    char target[NX_UNIT_NAME_MAX];
    bool require_target;
    bool release;
    uint64_t deadline_ms;
} nx_job;

typedef struct {
    uint64_t seq; /* monotonic per service; never reused */
    uint64_t at_ms;
    nx_service_state from;
    nx_service_state to;
} nx_service_transition;

typedef struct {
    nx_service_state state;
    uint64_t state_since_ms;
    uint64_t transition_seq;
    uint64_t last_active_ms;   /* most recent entry into RUNNING */
    uint64_t last_inactive_ms; /* most recent entry into STOPPED/FAILED */
    uint64_t last_active_seq;  /* transition sequence for last_active_ms */
    uint64_t last_inactive_seq;/* transition sequence for last_inactive_ms */
    uint64_t last_run_exit_ms; /* most recent terminal transition after RUNNING */
    uint64_t last_run_exit_seq;/* sequence for last_run_exit_ms */
    uint64_t incarnation;      /* manager lifetime; changes on manager reinitialization */
} nx_service_observation;

typedef struct {
    nx_unit unit;
    nx_manager *owner; /* set on load; used only for event emission */
    /* Read-only outside state.c; every transition goes through the engine. */
    nx_lifecycle life;
    nx_proc proc;
    bool has_proc;
    bool group_kill_sent;
    /* Monotonic timestamp of the last successful lifecycle transition. */
    uint64_t state_since_ms;
    uint64_t transition_seq;
    uint64_t last_active_ms;
    uint64_t last_inactive_ms;
    uint64_t last_active_seq;
    uint64_t last_inactive_seq;
    uint64_t last_run_exit_ms;
    uint64_t last_run_exit_seq;
    bool has_run_since_inactive;
    nx_service_transition transitions[NX_SERVICE_TRANSITION_LOG];
    size_t transition_next;

    /* ExecStop helper is manager-owned supervision, not a stack temporary. */
    nx_proc exec_stop;
    bool exec_stop_active;
    bool exec_stop_ran;
    bool exec_stop_kill_sent;
    uint64_t exec_stop_deadline_ms;

    /* ExecReload helper and derived operational phase. The lifecycle state
     * stays RUNNING throughout; this is not a new nx_service_state. */
    nx_proc reload;
    bool reload_active;
    bool reload_kill_sent;
    uint64_t reload_deadline_ms;

    uint64_t stop_deadline_ms;
    uint64_t start_deadline_ms;
    bool stop_signaled;
    bool start_timeout_hit;
    uint64_t restart_at_ms;
    bool restart_pending;
    bool stop_timeout_hit;
    bool fail_after_stop;

    unsigned restart_count;
    uint64_t restart_window_start_ms;

    int last_exit_code; /* -1 when unknown or killed by a signal */
    int last_signal;

    /* Activation packet waiting for the next spawn. It owns its fds. */
    nx_activation_packet activation;

    /* True when this unit was started by a direct request (CLI/IPC/socket/
     * timer) rather than only pulled in as a dependency. Shared dependency
     * release never stops an explicitly activated unit. */
    bool explicit_active;
    /* Dinit-style queued requests. STARTING/STOPPING are synchronous in the
     * current supervisor loop, but an opposite request accepted during the
     * window must survive as a target rather than be dropped. */
    bool start_queued;
    bool stop_queued;
    /* Observational activation provenance; explicit_active remains the
     * ownership decision. */
    unsigned activation_sources;
    /* Set by an explicit stop; when the unit actually reaches STOPPED the
     * scheduler releases dependencies that no active unit still requires. */
    bool release_pending;
    /* Backoff for a retried pending release. A failed stop must not spin the
     * single-threaded poll loop or flood the log. */
    uint64_t release_retry_at_ms;
    /* Count of live Accept=yes instances that pulled this unit in through
     * their dependency closure. A transient lease keeps the unit alive even
     * when no loaded service currently Requires it. */
    unsigned transient_leases;
    /* Unit activated outside the manager (prepared .socket/.timer node). */
    bool prepared;
    /* A start request arrived while a Conflicts= unit was stopping and the
     * request was accepted asynchronously. The normal poll loop starts this
     * unit once the conflicting owner releases. */
    bool conflict_start_pending;

    /* stdout/stderr captured into the structured sink while the manager has
     * one configured. fds stay readable after exit until both streams EOF. */
    nx_service_output output;
} nx_service;

/* One managed connection handler for Accept=yes socket activation. It is a
 * transient process, not a loaded Unit: the manager still owns its spawn and
 * reaping, so handlers cannot bypass process supervision. */
typedef struct {
    bool active;
    nx_manager *owner;
    char name[128];
    char service[NX_UNIT_NAME_MAX];
    char instance_id[32];
    nx_unit unit; /* template copy with %i expanded */
    /* Read-only outside state.c; same engine as long-running services. */
    nx_lifecycle life;
    nx_proc proc;
    bool has_proc;
    bool group_kill_sent;
    /* Monotonic timestamp of the last successful lifecycle transition. */
    uint64_t state_since_ms;
    uint64_t started_ms;
    int last_exit_code;
    int last_signal;

    /* Accept=yes packet: one connection descriptor plus layout/log policy.
     * The manager owns the descriptor and reuses it across restarts. */
    nx_activation_packet connection;
    char log_path[512];
    bool restart_pending;
    uint64_t restart_at_ms;
    unsigned restart_count;
    uint64_t restart_window_start_ms;

    /* Service-table indices acquired by this instance's dependency closure.
     * The leases survive a handler restart and are released exactly once when
     * the instance slot is closed. */
    size_t lease_deps[NX_UNIT_MAX];
    size_t lease_count;

    /* Handler stdout/stderr. The raw mirror preserves the historical
     * <log_dir>/<instance>.log while structured records go to the sink. */
    nx_service_output output;
    /* The process group is gone but an escaped descendant may still hold the
     * write ends. Keep the instance slot alive across poll iterations until
     * both streams reach EOF or the bounded grace expires. */
    bool output_closing;
    uint64_t output_deadline_ms;
} nx_instance;

struct nx_manager {
    nx_service services[NX_UNIT_MAX];
    size_t count;
    uint64_t incarnation;
    nx_job jobs[NX_JOB_MAX];
    uint64_t job_seq;
    bool in_poll;
    nx_instance instances[NX_INSTANCE_MAX];
    size_t instance_count;
    unsigned instance_seq;
    char last_error[256];
    /* Pending spawn-abort containment cleanup is independent supervision
     * state and must not overwrite the last service/scheduler error. */
    char cleanup_error[256];

    /* Persistent runtime topology built on load. Start/restart plans are
     * queries over this graph instead of copies of the unit table. */
    nx_service_graph graph;
    nx_event_hook event_hook;
    void *event_ctx;
    uint64_t request_id;
    uint64_t request_seq;

    /* Optional structured sink. NULL (or a closed sink) disables capture and
     * keeps the historical inherit-stdio behavior. */
    nx_log_sink *log;
};

/* Initial construction only. Do not call on a live manager; use
 * nx_manager_shutdown() and wait for successful completion before reloading. */
void nx_manager_init(nx_manager *mgr);

/* Set the cgroup base used for automatic per-service containment. PID 1 uses
 * this after migrating itself into init.scope so services stay siblings under
 * the manager root instead of nesting inside init.scope. Call before the first
 * start. NULL restores discovery from the manager's own cgroup. */
void nx_manager_set_cgroup_root(nx_manager *mgr, const char *root);

/* Load a unit directory into an initialized manager. A second load is allowed
 * only when the previous manager is quiescent: services/instances are stopped,
 * jobs and leases are gone, and process/containment cleanup has completed.
 * Unsafe reload returns NX_ERR_CONFLICT without resetting the old manager.
 * This is not an online Runtime reload: Socket/Timer/IPC ownership belongs to
 * nx_runtime. */
nx_error nx_manager_load_dir(nx_manager *mgr, const char *dir, nx_unit_diag *diag);

/* Register units whose activation is owned outside the Service Manager
 * (currently .socket and .timer prepared by nx-runtime). They are represented
 * as Kind=internal / Ready=immediate nodes so the dependency planner can
 * order and release them; no command is spawned. Registration rebuilds the
 * graph and must happen before the first start. A name must end in .socket or
 * .timer and must not duplicate a loaded service. */
nx_error nx_manager_register_prepared_units(nx_manager *mgr, const char *const *names,
                                            size_t count, nx_unit_diag *diag);

size_t nx_manager_count(const nx_manager *mgr);
/* Count of real .service units, excluding prepared socket/timer nodes. */
size_t nx_manager_service_count(const nx_manager *mgr);
/* True when this exact pid is a live child record the manager still owns and
 * will reap itself (service, ExecStop/ExecReload helper, or instance). PID 1
 * orphan reapers use this to avoid stealing a managed zombie. */
bool nx_manager_owns_pid(const nx_manager *mgr, pid_t pid);
nx_service *nx_manager_find(nx_manager *mgr, const char *name);
const nx_service *nx_manager_find_const(const nx_manager *mgr, const char *name);
nx_service_state nx_manager_state(const nx_manager *mgr, const char *name);

/* Operationally derived phase for status/tooling. The enum lives in state.h
 * with the lifecycle engine; phases never add transitions of their own. */
nx_service_phase nx_service_phase_of(const nx_service *svc);
nx_service_phase nx_manager_phase(const nx_manager *mgr, const char *name);

/* Last scheduler or pending-cleanup diagnostic (missing dependency, cycle,
 * conflict, or unconfirmed spawn-abort cleanup). */
const char *nx_manager_error_message(const nx_manager *mgr);

/* Diagnostic for pending spawn-abort containment cleanup. Kept separate from
 * the service/scheduler error so a persistent cleanup cannot hide the reason
 * a service actually failed. */
const char *nx_manager_cleanup_error_message(const nx_manager *mgr);

/* Monotonic time of the unit's last lifecycle transition. Returns 0 when the
 * unit is unknown. */
uint64_t nx_manager_state_since_ms(const nx_manager *mgr, const char *name);

/* Current state plus the historical timestamps needed by a polling consumer
 * that may have missed an intermediate transition. */
bool nx_manager_service_observation(const nx_manager *mgr, const char *name,
                                    nx_service_observation *out);
/* Copy up to `max` transitions newer than `after_seq`, in sequence order.
 * `lost` is set when the ring no longer holds the first transition the caller
 * needed, or when the result was truncated. Reconcile against observation
 * sequence watermarks (and its manager incarnation), not millisecond ordering. */
size_t nx_manager_transitions_since(const nx_manager *mgr, const char *name,
                                    uint64_t after_seq, nx_service_transition *out,
                                    size_t max, bool *lost);

/* Unified event hook. The hook runs after a legal transition and after each
 * control operation; it must copy and return, never block. */
void nx_manager_set_event_hook(nx_manager *mgr, nx_event_hook hook, void *ctx);

/* Attach the structured sink used for service stdout/stderr. Call after
 * nx_manager_load_dir(): load re-initializes the manager. */
void nx_manager_set_log_sink(nx_manager *mgr, nx_log_sink *log);

/* Close all captured stdout/stderr descriptors. Call after shutdown, before
 * the structured sink itself is closed. */
void nx_manager_close_outputs(nx_manager *mgr);
uint64_t nx_manager_next_request_id(nx_manager *mgr);
void nx_manager_set_request_id(nx_manager *mgr, uint64_t request_id);
uint64_t nx_manager_request_id(const nx_manager *mgr);

/* Persistent dependency topology. */
const nx_service_graph *nx_manager_graph(const nx_manager *mgr);

/* Number of active (STARTING/RUNNING) units that hard-require `name`. */
size_t nx_manager_active_requires(const nx_manager *mgr, const char *name);
bool nx_manager_is_explicit(const nx_manager *mgr, const char *name);

/* Start the named unit plus its dependency closure. Returns NX_OK only when
 * the unit is running afterwards; dependency/cycle/conflict failures are
 * reported, never masked. */
nx_error nx_manager_start(nx_manager *mgr, const char *name);
nx_error nx_manager_start_from(nx_manager *mgr, const char *name,
                               nx_activation_reason source);
/* Queue one start request and return immediately. The dependency closure is
 * advanced by nx_manager_poll(); dependents wait until every lower level unit
 * is RUNNING, so a scripted readiness transaction never blocks the loop. */
nx_error nx_manager_start_async(nx_manager *mgr, const char *name,
                                nx_activation_reason source);
/* Runtime event-loop activation: fully async, including Conflicts= stops. */
nx_error nx_manager_start_runtime_async(nx_manager *mgr, const char *name,
                                        nx_activation_reason source);
/* Queue a stop closure and return immediately. The reverse-dependency order
 * and per-unit STOPPING steps are advanced by nx_manager_poll(). */
nx_error nx_manager_stop_async(nx_manager *mgr, const char *name);
/* Queue stop then start as one observable restart request. Reaching the
 * stopped state is required before the queued start is applied. */
nx_error nx_manager_restart_async(nx_manager *mgr, const char *name);
size_t nx_manager_job_count(const nx_manager *mgr);
/* True when this unit is covered by an active start/stop job. */
bool nx_manager_service_busy(const nx_manager *mgr, const char *name);
/* Worst-case remaining budget for the active jobs, derived from the units'
 * TimeoutStartSec/TimeoutStopSec instead of a fixed wall-clock limit. */
uint64_t nx_manager_job_wait_ms(const nx_manager *mgr);

/* The one activation entry point. The packet kind decides the lifecycle
 * class: SERVICE starts the long-running unit with a listener set, CONNECTION
 * starts a transient handler for one accepted connection. Both use the same
 * packet and the same descriptor planner in the process layer. A non-NULL
 * packet transfers fd ownership on entry; every path closes them, including
 * an invalid manager. A NULL packet carries no fds and is rejected without
 * side effects. The parameter is intentionally non-const because rejection
 * paths clear fd_count and mark descriptors closed, so callers must not pass
 * a read-only or static packet. */
nx_error nx_manager_start_activation(nx_manager *mgr, nx_activation_packet *packet);
/* Runtime variant: transfers packet ownership and returns without waiting for
 * the start job to reach its terminal state. */
nx_error nx_manager_start_activation_async(nx_manager *mgr,
                                           nx_activation_packet *packet);
size_t nx_manager_instance_count(const nx_manager *mgr);
size_t nx_manager_instance_count_service(const nx_manager *mgr, const char *service);
nx_service_state nx_manager_instance_state(const nx_manager *mgr, const char *name);
bool nx_manager_instance_name(const nx_manager *mgr, size_t index, char *out, size_t cap);

/* Start every loaded unit, honouring the same dependency rules. */
nx_error nx_manager_start_all(nx_manager *mgr);

/* Stop the named unit and every loaded unit that Requires it (reverse
 * dependency propagation). Drives queued jobs to completion; SIGKILL is used
 * only after TimeoutStopSec. */
nx_error nx_manager_stop(nx_manager *mgr, const char *name);

/* Stop then start again. */
nx_error nx_manager_restart(nx_manager *mgr, const char *name);

/* Run ExecReload as a manager-supervised helper while the service stays in
 * RUNNING. Does not change nx_service_state; phase reports RELOADING. */
nx_error nx_manager_reload(nx_manager *mgr, const char *name);

/* Stop every active unit; dependents are stopped before their Requires. */
nx_error nx_manager_shutdown(nx_manager *mgr);

/* Process exits, stop deadlines and restart timers. Sleeps at most
 * `timeout_ms` when nothing changed; returns the number of state changes. */
unsigned nx_manager_poll(nx_manager *mgr, unsigned timeout_ms);

/* Poll until `name` reaches `want` or the timeout expires. */
nx_error nx_manager_wait_state(nx_manager *mgr, const char *name, nx_service_state want,
                               unsigned timeout_ms);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_SERVICE_MANAGER_H */
