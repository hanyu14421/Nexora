#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>
#include <string.h>

void nx_mgr_emit_state_event(nx_service *svc, nx_service_state from, nx_service_state to,
                             const char *reason)
{
    nx_manager *mgr;
    nx_event event;

    if (svc == NULL) {
        return;
    }
    mgr = svc->owner;
    if (mgr == NULL || mgr->event_hook == NULL) {
        return;
    }
    memset(&event, 0, sizeof(event));
    event.timestamp_ms = nx_mgr_now_ms();
    event.type = NX_EVENT_STATE;
    (void)snprintf(event.module, sizeof(event.module), "service");
    (void)snprintf(event.unit, sizeof(event.unit), "%s", svc->unit.name);
    event.old_state = from;
    event.new_state = to;
    event.phase = nx_service_phase_of(svc);
    event.result = NX_OK;
    event.pid = svc->has_proc ? svc->proc.pid : 0;
    event.request_id = mgr->request_id;
    if (reason != NULL) {
        (void)snprintf(event.message, sizeof(event.message), "%s", reason);
    }
    mgr->event_hook(mgr->event_ctx, &event);
}


static nx_service_phase phase_from_state(nx_service_state state)
{
    switch (state) {
    case NX_SERVICE_STARTING:
        return NX_PHASE_ACTIVATING;
    case NX_SERVICE_RUNNING:
        return NX_PHASE_ACTIVE;
    case NX_SERVICE_STOPPING:
        return NX_PHASE_DEACTIVATING;
    case NX_SERVICE_FAILED:
        return NX_PHASE_FAILED;
    case NX_SERVICE_STOPPED:
    default:
        return NX_PHASE_INACTIVE;
    }
}

bool nx_mgr_set_instance_state_from(nx_manager *mgr, nx_instance *inst, nx_service_state to,
                                    uint64_t now, const char *reason)
{
    nx_service_state from;
    nx_event event;

    if (mgr == NULL || inst == NULL) {
        return false;
    }
    from = nx_lifecycle_state(&inst->life);
    if (!nx_lifecycle_transition(&inst->life, to, now, reason)) {
        return false;
    }
    if (mgr->event_hook == NULL) {
        return true;
    }
    memset(&event, 0, sizeof(event));
    event.timestamp_ms = now;
    event.type = NX_EVENT_STATE;
    event.old_state = from;
    event.new_state = to;
    event.phase = phase_from_state(to);
    event.result = NX_OK;
    event.pid = inst->has_proc ? inst->proc.pid : 0;
    event.request_id = mgr->request_id;
    (void)snprintf(event.module, sizeof(event.module), "instance");
    (void)snprintf(event.unit, sizeof(event.unit), "%.*s", (int)sizeof(event.unit) - 1,
                       inst->name);
    if (reason != NULL) {
        (void)snprintf(event.message, sizeof(event.message), "%s", reason);
    }
    mgr->event_hook(mgr->event_ctx, &event);
    return true;
}

bool nx_mgr_set_instance_state(nx_manager *mgr, nx_instance *inst, nx_service_state to,
                               const char *reason)
{
    return nx_mgr_set_instance_state_from(mgr, inst, to, nx_mgr_now_ms(), reason);
}

void nx_mgr_emit_operation(nx_manager *mgr, nx_event_type type, const char *unit,
                           nx_error result, const char *message)
{
    nx_event event;

    if (mgr == NULL || mgr->event_hook == NULL) {
        return;
    }
    memset(&event, 0, sizeof(event));
    event.timestamp_ms = nx_mgr_now_ms();
    event.type = type;
    (void)snprintf(event.module, sizeof(event.module), "service");
    (void)snprintf(event.unit, sizeof(event.unit), "%s", unit == NULL ? "" : unit);
    event.result = result;
    event.request_id = mgr->request_id;
    if (unit != NULL) {
        nx_service *svc = nx_mgr_find_service(mgr, unit);
        if (svc != NULL) {
            nx_service_state state = nx_lifecycle_state(&svc->life);
            event.old_state = state;
            event.new_state = state;
            event.phase = nx_service_phase_of(svc);
            event.pid = svc->has_proc ? svc->proc.pid : 0;
        }
    }
    if (message != NULL) {
        (void)snprintf(event.message, sizeof(event.message), "%s", message);
    }
    mgr->event_hook(mgr->event_ctx, &event);
}

void nx_mgr_emit_custom(nx_manager *mgr, nx_event_type type, const char *module,
                        const char *unit, nx_error result, const char *message, int pid)
{
    nx_event event;

    if (mgr == NULL || mgr->event_hook == NULL) {
        return;
    }
    memset(&event, 0, sizeof(event));
    event.timestamp_ms = nx_mgr_now_ms();
    event.type = type;
    (void)snprintf(event.module, sizeof(event.module), "%s", module == NULL ? "" : module);
    (void)snprintf(event.unit, sizeof(event.unit), "%s", unit == NULL ? "" : unit);
    event.result = result;
    event.pid = pid;
    event.request_id = mgr->request_id;
    if (message != NULL) {
        (void)snprintf(event.message, sizeof(event.message), "%s", message);
    }
    mgr->event_hook(mgr->event_ctx, &event);
}

void nx_mgr_set_release(const nx_manager *mgr, const char *name)
{
    nx_service *svc = nx_mgr_find_service((nx_manager *)mgr, name);

    if (svc != NULL) {
        svc->release_pending = true;
    }
}

void nx_manager_set_log_sink(nx_manager *mgr, nx_log_sink *log)
{
    if (mgr != NULL) {
        mgr->log = log;
    }
}

void nx_manager_set_event_hook(nx_manager *mgr, nx_event_hook hook, void *ctx)
{
    if (mgr == NULL) {
        return;
    }
    mgr->event_hook = hook;
    mgr->event_ctx = ctx;
}

uint64_t nx_manager_next_request_id(nx_manager *mgr)
{
    if (mgr == NULL) {
        return 0;
    }
    mgr->request_seq++;
    if (mgr->request_seq == 0) {
        mgr->request_seq = 1;
    }
    return mgr->request_seq;
}

void nx_manager_set_request_id(nx_manager *mgr, uint64_t request_id)
{
    if (mgr != NULL) {
        mgr->request_id = request_id;
    }
}

uint64_t nx_manager_request_id(const nx_manager *mgr)
{
    return mgr == NULL ? 0 : mgr->request_id;
}

const nx_service_graph *nx_manager_graph(const nx_manager *mgr)
{
    return mgr == NULL ? NULL : &mgr->graph;
}

size_t nx_manager_active_requires(const nx_manager *mgr, const char *name)
{
    size_t i;
    size_t count = 0;

    if (mgr == NULL || name == NULL) {
        return 0;
    }
    for (i = 0; i < mgr->count; i++) {
        const nx_service *svc = &mgr->services[i];
        nx_service_state state = nx_lifecycle_state(&svc->life);
        if (strcmp(svc->unit.name, name) == 0) {
            continue;
        }
        if (state != NX_SERVICE_STARTING && state != NX_SERVICE_RUNNING) {
            continue;
        }
        if (nx_mgr_list_contains((const char *)svc->unit.requires,
                                 svc->unit.requires_count, name)) {
            count++;
        }
    }
    /* Accept=yes instances are transient but still active owners. Their
     * leases already block release; this count keeps the public query and any
     * future scheduler path from under-reporting them. */
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        const nx_instance *inst = &mgr->instances[i];
        nx_service_state state;
        if (!inst->active) {
            continue;
        }
        state = nx_lifecycle_state(&inst->life);
        if (state != NX_SERVICE_STARTING && state != NX_SERVICE_RUNNING) {
            continue;
        }
        if (nx_mgr_list_contains((const char *)inst->unit.requires,
                                 inst->unit.requires_count, name)) {
            count++;
        }
    }
    return count;
}

bool nx_manager_is_explicit(const nx_manager *mgr, const char *name)
{
    const nx_service *svc = nx_manager_find_const(mgr, name);

    return svc != NULL && svc->explicit_active;
}
