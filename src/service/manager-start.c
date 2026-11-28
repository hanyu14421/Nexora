#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>

nx_error nx_manager_start(nx_manager *mgr, const char *name)
{
    return nx_manager_start_from(mgr, name, NX_ACTIVATION_EXPLICIT);
}

nx_error nx_manager_start_from(nx_manager *mgr, const char *name,
                               nx_activation_reason source)
{
    nx_start_plan plan;
    nx_unit_diag diag;
    nx_error err;
    unsigned failed = 0;
    nx_service *requested;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    requested = nx_mgr_find_service(mgr, name);
    if (requested != NULL) {
        requested->activation_sources |= (unsigned)source;
        nx_lifecycle_set_target(&requested->life, NX_TARGET_STARTED);
        requested->explicit_active = true;
        requested->release_pending = false;
        if (nx_lifecycle_state(&requested->life) == NX_SERVICE_STARTING) {
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                                  "start request merged with in-flight start");
            return NX_OK;
        }
        if (nx_lifecycle_state(&requested->life) == NX_SERVICE_STOPPING) {
            /* Dinit-style target: keep the stop in flight, remember that the
             * service must start again once it reaches STOPPED. */
            requested->start_queued = true;
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                                  "start queued behind in-flight stop");
            return NX_OK;
        }
    }
    /* Plan from the persistent runtime graph. */
    err = nx_service_graph_plan(&mgr->graph, name, &plan, &diag);
    if (err != NX_OK) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s", nx_unit_diag_message(&diag));
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, err, nx_unit_diag_message(&diag));
        return err;
    }
    err = nx_mgr_stop_conflicts(mgr, &plan);
    if (err != NX_OK) {
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, err, mgr->last_error);
        return err;
    }
    {
        nx_service *target = nx_mgr_find_service(mgr, name);
        if (target != NULL) {
            target->explicit_active = true;
            target->release_pending = false;
            target->activation_sources |= (unsigned)source;
            nx_lifecycle_set_target(&target->life, NX_TARGET_STARTED);
        }
    }
    err = nx_mgr_run_plan(mgr, &plan, mgr->count, name, true, &failed);
    if (err != NX_OK) {
        nx_service *target = nx_mgr_find_service(mgr, name);
        if (target != NULL) {
            target->explicit_active = false;
            target->release_pending = true;
            target->start_queued = false;
            nx_lifecycle_set_target(&target->life, NX_TARGET_STOPPED);
            /* The failed target may have already brought dependencies up:
             * releasing them must not wait for a later stop/poll cycle. */
            nx_mgr_release_after_failed_start(mgr, name);
        }
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, err,
                          err == NX_OK ? "started" : mgr->last_error);
    return err;
}

nx_error nx_manager_start_all(nx_manager *mgr)
{
    nx_start_plan plan;
    nx_unit_diag diag;
    size_t i;
    unsigned failed = 0;
    nx_error err;

    if (mgr == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr->count == 0) {
        return NX_OK;
    }
    err = nx_service_graph_plan(&mgr->graph, NULL, &plan, &diag);
    if (err != NX_OK) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s", nx_unit_diag_message(&diag));
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, NULL, err, nx_unit_diag_message(&diag));
        return err;
    }
    err = nx_mgr_stop_conflicts(mgr, &plan);
    if (err != NX_OK) {
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, NULL, err, mgr->last_error);
        return err;
    }
    for (i = 0; i < mgr->count; i++) {
        mgr->services[i].explicit_active = true;
        mgr->services[i].release_pending = false;
        mgr->services[i].activation_sources |= NX_ACTIVATION_EXPLICIT;
        nx_lifecycle_set_target(&mgr->services[i].life, NX_TARGET_STARTED);
    }
    err = nx_mgr_run_plan(mgr, &plan, mgr->count, NULL, false, &failed);
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, NULL, err,
                          err == NX_OK ? "started all" : mgr->last_error);
    return err;
}

