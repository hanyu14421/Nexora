#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>
#include <string.h>

static bool restart_active_state(const nx_service *svc)
{
    nx_service_state state = nx_lifecycle_state(&svc->life);

    return state == NX_SERVICE_RUNNING || state == NX_SERVICE_STARTING ||
           state == NX_SERVICE_STOPPING;
}

static void collect_restart_dependents(nx_manager *mgr, const char *parent,
                                       bool *visited, char names[][NX_UNIT_NAME_MAX],
                                       size_t *count)
{
    size_t i;

    for (i = 0; i < mgr->count; i++) {
        nx_service *dep = &mgr->services[i];

        if (visited[i] || !restart_active_state(dep)) {
            continue;
        }
        if (!nx_mgr_list_contains((const char *)dep->unit.requires,
                                  dep->unit.requires_count, parent)) {
            continue;
        }
        visited[i] = true;
        if (*count < NX_UNIT_MAX) {
            (void)snprintf(names[*count], NX_UNIT_NAME_MAX, "%s", dep->unit.name);
            (*count)++;
        }
        collect_restart_dependents(mgr, dep->unit.name, visited, names, count);
    }
}

static void mark_restart_dependents(nx_manager *mgr, const char *parent, bool *visited)
{
    size_t i;

    for (i = 0; i < mgr->count; i++) {
        nx_service *dep = &mgr->services[i];

        if (visited[i] || !restart_active_state(dep)) {
            continue;
        }
        if (!nx_mgr_list_contains((const char *)dep->unit.requires,
                                  dep->unit.requires_count, parent)) {
            continue;
        }
        visited[i] = true;
        (void)snprintf(dep->restart_after, sizeof(dep->restart_after), "%s", parent);
        mark_restart_dependents(mgr, dep->unit.name, visited);
    }
}

nx_error nx_manager_restart_async(nx_manager *mgr, const char *name)
{
    nx_service *svc;
    nx_error err;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    svc = nx_mgr_find_service(mgr, name);
    if (svc == NULL) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "unknown unit '%s'", name);
        return NX_ERR_NOT_FOUND;
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPED ||
        (nx_lifecycle_state(&svc->life) == NX_SERVICE_FAILED && !svc->has_proc &&
         !svc->exec_stop_active && !svc->restart_pending)) {
        err = nx_manager_start_async(mgr, name, NX_ACTIVATION_EXPLICIT);
    } else {
        bool visited[NX_UNIT_MAX] = {false};
        err = nx_mgr_stop_with_release_async(mgr, name, false);
        if (err == NX_OK) {
            /* The stop job already collected Requires dependents. Mark them
             * after the stop request (stop_async clears their own marker) so
             * they are restarted once this direct parent is RUNNING. */
            mark_restart_dependents(mgr, name, visited);
            svc = nx_mgr_find_service(mgr, name);
            if (svc != NULL) {
                svc->start_queued = true;
                svc->explicit_active = true;
                svc->release_pending = false;
                svc->activation_sources |= NX_ACTIVATION_EXPLICIT;
                nx_lifecycle_set_target(&svc->life, NX_TARGET_STARTED);
            }
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK, "restart queued");
        }
    }
    return err;
}

nx_error nx_manager_restart(nx_manager *mgr, const char *name)
{
    char dependents[NX_UNIT_MAX][NX_UNIT_NAME_MAX];
    size_t dependent_count = 0;
    bool visited[NX_UNIT_MAX] = {false};
    nx_error err;
    nx_error start_err;
    size_t i;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* Capture the active Requires closure before the stop job clears it.
     * collect_restart_dependents() walks from direct dependents outward; the
     * resulting order restarts the nearest level first. */
    collect_restart_dependents(mgr, name, visited, dependents, &dependent_count);
    err = nx_mgr_stop_with_release(mgr, name, false);
    if (err != NX_OK) {
        return err;
    }
    start_err = nx_manager_start(mgr, name);
    if (start_err == NX_OK) {
        for (i = 0; i < dependent_count; i++) {
            nx_error dep_err = nx_manager_start(mgr, dependents[i]);
            if (dep_err != NX_OK) {
                start_err = dep_err;
                break;
            }
        }
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, start_err,
                          start_err == NX_OK ? "restarted with dependents" : mgr->last_error);
    return start_err;
}

