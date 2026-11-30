#define _POSIX_C_SOURCE 200809L

#include "nexora/runtime/runtime.h"
#include "recovery-internal.h"
#include "shutdown-internal.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static void set_error(nx_runtime *runtime, const char *message)
{
    if (runtime == NULL) {
        return;
    }
    (void)snprintf(runtime->last_error, sizeof(runtime->last_error), "%s", message);
}
static void append_cleanup_error(char *summary, size_t cap, const char *name,
                                 const char *message)
{
    size_t used;

    if (summary == NULL || cap == 0) {
        return;
    }
    used = strlen(summary);
    if (used >= cap - 1) {
        return;
    }
    (void)snprintf(summary + used, cap - used, "%s%s: %s", used == 0 ? "" : "; ",
                   name, message == NULL || message[0] == '\0' ? "failed" : message);
}
static void name_with_suffix(char *dst, size_t cap, const char *stem, const char *suffix)
{
    size_t stem_len = strlen(stem);
    size_t suffix_len = strlen(suffix);

    if (cap == 0) {
        return;
    }
    if (stem_len + suffix_len >= cap) {
        stem_len = cap - 1u - suffix_len;
    }
    if (stem_len > 0) {
        memcpy(dst, stem, stem_len);
    }
    memcpy(dst + stem_len, suffix, suffix_len);
    dst[stem_len + suffix_len] = '\0';
}
static void normalize_service_name(char *name)
{
    size_t len = strlen(name);

    if (len > 8 && strcmp(name + len - 8, ".service") == 0) {
        name[len - 8] = '\0';
    }
}
static bool service_exists(const nx_manager *manager, const char *name)
{
    char normalized[NX_UNIT_NAME_MAX];

    (void)snprintf(normalized, sizeof(normalized), "%s", name);
    normalize_service_name(normalized);
    if (nx_manager_find_const(manager, normalized) != NULL) {
        return true;
    }
    {
        char *at = strchr(normalized, '@');
        if (at != NULL) {
            char base[NX_UNIT_NAME_MAX];
            size_t n = (size_t)(at - normalized) + 1;
            if (n < sizeof(base)) {
                memcpy(base, normalized, n);
                base[n] = '\0';
                return nx_manager_find_const(manager, base) != NULL;
            }
        }
    }
    return false;
}
static nx_error validate_links(nx_runtime *runtime)
{
    size_t i;

    for (i = 0; i < runtime->activation.unit_count; i++) {
        const nx_socket_unit *unit = &runtime->activation.units[i];
        if (!service_exists(&runtime->manager, unit->service)) {
            char msg[160];
            (void)snprintf(msg, sizeof(msg),
                           "socket '%s' points at unknown service '%s'", unit->name,
                           unit->service);
            set_error(runtime, msg);
            return NX_ERR_NOT_FOUND;
        }
    }
    for (i = 0; i < runtime->timers.unit_count; i++) {
        const nx_timer_unit *unit = &runtime->timers.units[i];
        if (!service_exists(&runtime->manager, unit->service)) {
            char msg[160];
            (void)snprintf(msg, sizeof(msg),
                           "timer '%s' points at unknown service '%s'", unit->name,
                           unit->service);
            set_error(runtime, msg);
            return NX_ERR_NOT_FOUND;
        }
    }
    return NX_OK;
}
static void runtime_event_hook(void *ctx, const nx_event *event)
{
    nx_runtime *runtime = ctx;

    if (runtime == NULL || event == NULL) {
        return;
    }
    (void)nx_event_bus_publish(&runtime->events, *event);
    (void)nx_event_bus_publish(&runtime->log_events, *event);
}
static void runtime_emit(nx_runtime *runtime, nx_event_type type, const char *module,
                         const char *unit, nx_error result, const char *message)
{
    nx_event event;

    memset(&event, 0, sizeof(event));
    event.type = type;
    (void)snprintf(event.module, sizeof(event.module), "%s", module);
    (void)snprintf(event.unit, sizeof(event.unit), "%s", unit == NULL ? "" : unit);
    event.result = result;
    event.request_id = nx_manager_request_id(&runtime->manager);
    if (message != NULL) {
        (void)snprintf(event.message, sizeof(event.message), "%s", message);
    }
    (void)nx_event_bus_publish(&runtime->events, event);
    (void)nx_event_bus_publish(&runtime->log_events, event);
}

void nx_runtime_init(nx_runtime *runtime)
{
    size_t i;

    if (runtime == NULL) {
        return;
    }
    memset(runtime, 0, sizeof(*runtime));
    nx_manager_init(&runtime->manager);
    nx_activation_init(&runtime->activation);
    nx_timers_init(&runtime->timers);
    nx_event_bus_init(&runtime->events);
    nx_event_bus_init(&runtime->log_events);
    nx_log_init(&runtime->log);
    nx_ipc_init(&runtime->ipc);
    for (i = 0; i < NX_UNIT_MAX; i++) {
        runtime->last_state[i] = NX_SERVICE_STOPPED;
    }
}

nx_error nx_runtime_load(nx_runtime *runtime, const char *unit_dir, const char *state_dir,
                         const char *log_path, const char *control_path)
{
    nx_error err;

    if (runtime == NULL || unit_dir == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* runtime_init() is construction-only. Never memset a loaded runtime:
     * doing so would orphan listener, timer, IPC, log and manager ownership. */
    if (runtime->loaded || runtime->started || runtime->stopping) {
        return NX_ERR_CONFLICT;
    }
    nx_runtime_init(runtime);
    (void)snprintf(runtime->unit_dir, sizeof(runtime->unit_dir), "%s", unit_dir);
    if (state_dir != NULL) {
        (void)snprintf(runtime->state_dir, sizeof(runtime->state_dir), "%s", state_dir);
    }
    if (control_path != NULL) {
        (void)snprintf(runtime->control_path, sizeof(runtime->control_path), "%s",
                       control_path);
    }
    if (log_path != NULL) {
        (void)snprintf(runtime->log_path, sizeof(runtime->log_path), "%s", log_path);
    }
    err = nx_manager_load_dir(&runtime->manager, unit_dir, &runtime->last_diag);
    if (err != NX_OK) {
        set_error(runtime, nx_unit_diag_message(&runtime->last_diag));
        return err;
    }
    err = nx_activation_load_dir(&runtime->activation, unit_dir, &runtime->last_diag);
    if (err != NX_OK) {
        set_error(runtime, nx_activation_error(&runtime->activation));
        return err;
    }
    err = nx_timers_load_dir(&runtime->timers, unit_dir, &runtime->last_diag);
    if (err != NX_OK) {
        set_error(runtime, nx_timers_error(&runtime->timers));
        return err;
    }
    err = validate_links(runtime);
    if (err != NX_OK) {
        return err;
    }
    {
        char names[NX_SOCKET_UNIT_MAX + NX_TIMER_MAX][NX_UNIT_NAME_MAX];
        const char *refs[NX_SOCKET_UNIT_MAX + NX_TIMER_MAX];
        size_t name_count = 0;
        size_t i;

        /* Parsed units store the filename stem; the dependency graph uses the
         * full unit name so a socket and service with the same stem stay
         * distinct. */
        for (i = 0; i < runtime->activation.unit_count &&
                    name_count < sizeof(refs) / sizeof(refs[0]); i++) {
            name_with_suffix(names[name_count], sizeof(names[name_count]),
                             runtime->activation.units[i].name, ".socket");
            refs[name_count] = names[name_count];
            name_count++;
        }
        for (i = 0; i < runtime->timers.unit_count &&
                    name_count < sizeof(refs) / sizeof(refs[0]); i++) {
            name_with_suffix(names[name_count], sizeof(names[name_count]),
                             runtime->timers.units[i].name, ".timer");
            refs[name_count] = names[name_count];
            name_count++;
        }
        /* Sockets are bound and timers are armed by nx_runtime_start() before
         * any service can be started. Registering them as prepared internal
         * nodes lets a service Require= a .socket/.timer and get correct
         * ordering/release semantics without the manager spawning anything. */
        err = nx_manager_register_prepared_units(&runtime->manager, refs, name_count,
                                                 &runtime->last_diag);
        if (err != NX_OK) {
            set_error(runtime, nx_unit_diag_message(&runtime->last_diag));
            return err;
        }
    }
    nx_manager_set_event_hook(&runtime->manager, runtime_event_hook, runtime);
    if (runtime->state_dir[0] != '\0') {
        nx_timers_set_state_dir(&runtime->timers, runtime->state_dir);
    }
    if (runtime->log_path[0] != '\0' && strcmp(runtime->log_path, "none") != 0) {
        err = nx_log_open(&runtime->log, runtime->log_path, NX_LOG_INFO, NULL);
        if (err != NX_OK) {
            set_error(runtime, "cannot open structured log");
            return err;
        }
        nx_manager_set_log_sink(&runtime->manager, &runtime->log);
    }
    runtime->loaded = true;
    return NX_OK;
}
static nx_error rollback_start(nx_runtime *runtime, const char *stage, nx_error cause,
                               const char *cause_message)
{
    nx_error ipc_err;
    nx_error timer_err;
    nx_error activation_err;
    char cause_copy[256];
    char rollback[256] = "";

    (void)snprintf(cause_copy, sizeof(cause_copy), "%s",
                   cause_message == NULL ? nx_error_name(cause) : cause_message);
    runtime->started = false;
    ipc_err = nx_ipc_close(&runtime->ipc);
    if (ipc_err != NX_OK) {
        (void)snprintf(rollback + strlen(rollback), sizeof(rollback) - strlen(rollback),
                       "%sipc: %s", rollback[0] == '\0' ? "" : "; ",
                       nx_ipc_error(&runtime->ipc));
    }
    timer_err = nx_timers_stop(&runtime->timers);
    if (timer_err != NX_OK) {
        (void)snprintf(rollback + strlen(rollback), sizeof(rollback) - strlen(rollback),
                       "%stimers: %s", rollback[0] == '\0' ? "" : "; ",
                       nx_timers_error(&runtime->timers));
    }
    activation_err = nx_activation_close(&runtime->activation);
    if (activation_err != NX_OK) {
        (void)snprintf(rollback + strlen(rollback), sizeof(rollback) - strlen(rollback),
                       "%sactivation: %s", rollback[0] == '\0' ? "" : "; ",
                       nx_activation_error(&runtime->activation));
    }
    if (rollback[0] != '\0') {
        runtime->stopping = true;
        (void)snprintf(runtime->last_error, sizeof(runtime->last_error),
                       "%.64s failed: %.96s; rollback: %.70s", stage,
                       cause_copy, rollback);
    } else {
        runtime->stopping = false;
        (void)snprintf(runtime->last_error, sizeof(runtime->last_error),
                       "%.64s failed: %.150s", stage,
                       cause_copy);
    }
    return cause;
}

nx_error nx_runtime_start(nx_runtime *runtime)
{
    nx_error err;

    if (runtime == NULL || !runtime->loaded) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (runtime->started) {
        return NX_OK;
    }
    if (runtime->stopping) {
        set_error(runtime, "previous shutdown cleanup is incomplete; retry stop first");
        return NX_ERR_CONFLICT;
    }
    if (runtime->state_dir[0] != '\0') {
        if (mkdir(runtime->state_dir, 0700) != 0 && errno != EEXIST) {
            set_error(runtime, "cannot create state directory");
            return NX_ERR_IO;
        }
    }
    err = nx_activation_prepare(&runtime->activation);

    if (err != NX_OK) {
        return rollback_start(runtime, "activation prepare", err,
                              nx_activation_error(&runtime->activation));
    }
    err = nx_timers_start(&runtime->timers, &runtime->manager);

    if (err != NX_OK) {
        return rollback_start(runtime, "timer start", err, nx_timers_error(&runtime->timers));
    }
    if (runtime->control_path[0] != '\0') {
        err = nx_ipc_start(&runtime->ipc, runtime->control_path, &runtime->manager,
                           &runtime->activation, &runtime->timers, &runtime->events);
        if (err != NX_OK) {
            return rollback_start(runtime, "control socket start", err,
                                  nx_ipc_error(&runtime->ipc));
        }
        runtime->ipc.shutdown_request = nx_runtime_ipc_shutdown_request;
        runtime->ipc.shutdown_ctx = runtime;
        runtime->ipc.recovery_request = nx_runtime_ipc_recovery_request;
        runtime->ipc.recovery_ctx = runtime;
    }
    runtime->started = true;
    runtime_emit(runtime, NX_EVENT_OPERATION, "runtime", NULL, NX_OK,
                 "runtime started");
    return NX_OK;
}
static void activation_rearm_add(nx_runtime *runtime, const char *service)
{
    for (unsigned i = 0; i < runtime->activation_rearm_count; i++) {
        if (strcmp(runtime->activation_rearm_services[i], service) == 0) {
            return;
        }
    }
    if (runtime->activation_rearm_count >= NX_SOCKET_UNIT_MAX) {
        /* The socket unit cap bounds the number of distinct services too. */
        return;
    }
    (void)snprintf(runtime->activation_rearm_services[runtime->activation_rearm_count],
                   NX_UNIT_NAME_MAX, "%s", service);
    runtime->activation_rearm_count++;
}
static void activation_rearm_step(nx_runtime *runtime)
{
    unsigned i = 0;
    while (i < runtime->activation_rearm_count) {
        const char *service = runtime->activation_rearm_services[i];
        nx_service_state state = nx_manager_state(&runtime->manager, service);

        if (state == NX_SERVICE_STARTING || nx_manager_service_busy(&runtime->manager, service)) {
            i++;
            continue;
        }
        nx_activation_rearm(&runtime->activation, service);
        for (unsigned j = i + 1; j < runtime->activation_rearm_count; j++) {
            memcpy(runtime->activation_rearm_services[j - 1],
                   runtime->activation_rearm_services[j], NX_UNIT_NAME_MAX);
        }
        runtime->activation_rearm_count--;
        runtime->activation_rearm_services[runtime->activation_rearm_count][0] = '\0';
    }
}

static void dispatch_activation(nx_runtime *runtime)
{
    nx_activation_request request;
    bool ready = false;
    nx_error err;

    activation_rearm_step(runtime);
    nx_manager_set_request_id(&runtime->manager, 0);
    err = nx_activation_wait(&runtime->activation, 0, &request, &ready);
    if (err != NX_OK) {
        runtime_emit(runtime, NX_EVENT_ACTIVATION, "socket", NULL, err,
                     nx_activation_error(&runtime->activation));
        return;
    }
    if (!ready) {
        return;
    }
    {
        char service[NX_UNIT_NAME_MAX];
        nx_service_state state;
        (void)snprintf(service, sizeof(service), "%s", request.service);
        state = nx_manager_state(&runtime->manager, service);
        if (state == NX_SERVICE_RUNNING || state == NX_SERVICE_STARTING) {
            runtime->duplicate_suppressed++;
            nx_activation_packet_close(&request);
            nx_activation_rearm(&runtime->activation, service);
            runtime_emit(runtime, NX_EVENT_ACTIVATION, "socket", service, NX_OK,
                         "activation suppressed: unit already active");
            return;
        }
        runtime->socket_activations++;
        err = nx_manager_start_activation_async(&runtime->manager, &request);
        runtime_emit(runtime, NX_EVENT_ACTIVATION, "socket", service, err,
                     err == NX_OK ? "socket activation accepted"
                                  : nx_manager_error_message(&runtime->manager));
        if (err == NX_OK &&
            nx_manager_state(&runtime->manager, service) != NX_SERVICE_RUNNING) {
            activation_rearm_add(runtime, service);
        } else {
            nx_activation_rearm(&runtime->activation, service);
        }
    }
}

static void dispatch_timer(nx_runtime *runtime)
{
    nx_timer_event event;
    nx_error err;

    nx_manager_set_request_id(&runtime->manager, 0);
    err = nx_timers_poll_async(&runtime->timers, &runtime->manager, 0, &event);
    if (err != NX_OK) {
        runtime_emit(runtime, NX_EVENT_TIMER, "timer", NULL, err,
                     nx_timers_error(&runtime->timers));
        return;
    }
    if (!event.due) {
        return;
    }
    runtime->timer_fires++;
    runtime_emit(runtime, NX_EVENT_TIMER, "timer", event.service, event.error,
                 event.error == NX_OK ? "timer expired and submitted to manager"
                                      : nx_manager_error_message(&runtime->manager));
}

static void rearm_exited_services(nx_runtime *runtime)
{
    size_t i;

    for (i = 0; i < nx_manager_count(&runtime->manager); i++) {
        const nx_service *svc = &runtime->manager.services[i];
        nx_service_state state = nx_lifecycle_state(&svc->life);
        if (!runtime->have_last_state[i]) {
            runtime->last_state[i] = state;
            runtime->have_last_state[i] = true;
            continue;
        }
        if (runtime->last_state[i] != state &&
            (state == NX_SERVICE_STOPPED || state == NX_SERVICE_FAILED)) {
            nx_activation_rearm(&runtime->activation, svc->unit.name);
        }
        runtime->last_state[i] = state;
    }
}

unsigned nx_runtime_poll(nx_runtime *runtime, unsigned timeout_ms)
{
    unsigned changed = 0;

    if (runtime == NULL || !runtime->started) {
        return 0;
    }
    changed += nx_manager_poll(&runtime->manager, 0);
    nx_runtime_recovery_step(runtime);
    /* A failed boot transaction permits only the recovery service; queued
     * socket/timer activations must not pull normal units back in. */
    if (!runtime->recovery_attempted) {
        dispatch_activation(runtime);
        dispatch_timer(runtime);
    }
    rearm_exited_services(runtime);
    changed += nx_ipc_poll(&runtime->ipc, 0);
    (void)nx_event_bus_drain_log(&runtime->log_events, &runtime->log, 64);
    if (timeout_ms > 0) {
        struct timespec ts;
        ts.tv_sec = (time_t)(timeout_ms / 1000u);
        ts.tv_nsec = (long)(timeout_ms % 1000u) * 1000000L;
        (void)nanosleep(&ts, NULL);
    }
    return changed;
}

nx_error nx_runtime_step(nx_runtime *runtime, unsigned timeout_ms)
{
    if (runtime == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (runtime->stopping) {
        /* Retry the complete cleanup transaction, not just the manager. */
        return nx_runtime_stop(runtime);
    }
    if (!runtime->started) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    (void)nx_runtime_poll(runtime, timeout_ms);
    return NX_OK;
}

nx_error nx_runtime_stop(nx_runtime *runtime)
{
    nx_error err = NX_OK;
    nx_error manager_err;
    char summary[256] = "";

    if (runtime == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    runtime->stopping = true;
    {
        nx_error close_err = nx_ipc_close(&runtime->ipc);
        if (close_err != NX_OK) {
            err = close_err;
            append_cleanup_error(summary, sizeof(summary), "ipc",
                                 nx_ipc_error(&runtime->ipc));
        }
    }
    manager_err = nx_manager_shutdown(&runtime->manager);
    if (manager_err != NX_OK) {
        if (err == NX_OK) {
            err = manager_err;
        }
        append_cleanup_error(summary, sizeof(summary), "manager",
                             nx_manager_error_message(&runtime->manager));
    }
    {
        nx_error stop_err = nx_timers_stop(&runtime->timers);
        if (stop_err != NX_OK) {
            if (err == NX_OK) {
                err = stop_err;
            }
            append_cleanup_error(summary, sizeof(summary), "timers",
                                 nx_timers_error(&runtime->timers));
        }
        stop_err = nx_activation_close(&runtime->activation);
        if (stop_err != NX_OK) {
            if (err == NX_OK) {
                err = stop_err;
            }
            append_cleanup_error(summary, sizeof(summary), "activation",
                                 nx_activation_error(&runtime->activation));
        }
    }
    runtime->started = false;
    runtime->stopping = err != NX_OK;
    if (err == NX_OK) {
        set_error(runtime, "runtime stopped");
        runtime_emit(runtime, NX_EVENT_OPERATION, "runtime", NULL, NX_OK,
                     "runtime stopped");
    } else {
        set_error(runtime, summary);
        runtime_emit(runtime, NX_EVENT_OPERATION, "runtime", NULL, err, summary);
    }
    (void)nx_event_bus_drain_log(&runtime->log_events, &runtime->log, 64);
    return err;
}

void nx_runtime_close(nx_runtime *runtime)
{
    nx_error manager_err;

    if (runtime == NULL) {
        return;
    }
    /* Stop every source of new work before attempting service teardown. If
     * process/containment cleanup cannot be confirmed, retain the manager's
     * output pipes and log sink so the old lifetime remains diagnosable and
     * can continue to be polled/retried by the caller. */
    {
        nx_error close_err = nx_ipc_close(&runtime->ipc);
        if (close_err != NX_OK) {
            set_error(runtime, nx_ipc_error(&runtime->ipc));
        }
    }
    {
        nx_error stop_err = nx_timers_stop(&runtime->timers);
        if (stop_err != NX_OK) {
            set_error(runtime, nx_timers_error(&runtime->timers));
        }
        stop_err = nx_activation_close(&runtime->activation);
        if (stop_err != NX_OK) {
            set_error(runtime, nx_activation_error(&runtime->activation));
        }
    }

    manager_err = nx_manager_shutdown(&runtime->manager);
    if (manager_err != NX_OK) {
        set_error(runtime, nx_manager_error_message(&runtime->manager));
        runtime->started = false;
        runtime->stopping = true;
        return;
    }

    (void)nx_event_bus_drain_log(&runtime->log_events, &runtime->log, 64);
    nx_manager_close_outputs(&runtime->manager);
    nx_manager_set_log_sink(&runtime->manager, NULL);
    nx_log_close(&runtime->log);
    runtime->started = false;
    runtime->stopping = false;
    runtime->loaded = false;
}

void nx_runtime_set_log_filter(nx_runtime *runtime, nx_log_level min_level,
                               const char *unit_filter, const char *module_filter)
{
    if (runtime == NULL) {
        return;
    }
    nx_log_set_filter(&runtime->log, min_level, unit_filter, module_filter);
}

size_t nx_runtime_service_count(const nx_runtime *runtime)
{
    return runtime == NULL ? 0 : nx_manager_service_count(&runtime->manager);
}

const char *nx_runtime_error(const nx_runtime *runtime)
{
    return runtime == NULL ? "" : runtime->last_error;
}
