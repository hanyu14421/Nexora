#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>

static void start_failed_target(nx_manager *mgr, const char *name)
{
    nx_service *target = nx_mgr_find_service(mgr, name);

    if (target == NULL) {
        return;
    }
    target->explicit_active = false;
    target->conflict_start_pending = false;
    target->release_pending = true;
    target->start_queued = false;
    nx_lifecycle_set_target(&target->life, NX_TARGET_STOPPED);
    nx_mgr_release_after_failed_start(mgr, name);
}

static void note_start_request(nx_service *svc, nx_activation_reason source)
{
    svc->activation_sources |= (unsigned)source;
    nx_lifecycle_set_target(&svc->life, NX_TARGET_STARTED);
    svc->explicit_active = true;
    svc->release_pending = false;
    /* A newer start request supersedes a stop that was only queued behind
     * an earlier start job; the request that arrived last wins. */
    svc->stop_queued = false;
}

static bool stop_job_covers(const nx_manager *mgr, size_t service_index)
{
    size_t i;
    size_t j;

    for (i = 0; i < NX_JOB_MAX; i++) {
        const nx_job *job = &mgr->jobs[i];

        if (!job->active || job->done || job->kind != NX_JOB_STOP) {
            continue;
        }
        for (j = 0; j < job->stop_count; j++) {
            if (job->stop_order[j] == service_index) {
                return true;
            }
        }
    }
    return false;
}

static nx_error start_async_internal(nx_manager *mgr, const char *name,
                                     nx_activation_reason source, bool runtime_context)
{
    nx_start_plan plan;
    nx_unit_diag diag;
    nx_error err;
    nx_service *requested;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    requested = nx_mgr_find_service(mgr, name);
    if (requested != NULL) {
        nx_service_state state = nx_lifecycle_state(&requested->life);

        if (state == NX_SERVICE_STARTING) {
            note_start_request(requested, source);
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                                  "start request merged with in-flight start");
            return NX_OK;
        }
        if (state == NX_SERVICE_STOPPING) {
            note_start_request(requested, source);
            requested->start_queued = true;
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                                  "start queued behind in-flight stop");
            return NX_OK;
        }
        if (state == NX_SERVICE_RUNNING) {
            size_t index = (size_t)(requested - mgr->services);

            note_start_request(requested, source);
            if (index < mgr->count && stop_job_covers(mgr, index)) {
                /* The unit is still RUNNING only because the stop job has not
                 * stepped yet. The newer start must win, so queue it behind
                 * that stop instead of reporting "already running" and then
                 * letting the stop job leave the target STOPPED. */
                requested->start_queued = true;
                nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                                      "start queued behind in-flight stop");
                return NX_OK;
            }
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK, "already running");
            return NX_OK;
        }
        if (requested->conflict_start_pending) {
            note_start_request(requested, source);
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                                  "start already queued behind conflict stop");
            return NX_OK;
        }
        if (requested->has_proc) {
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                           "unit '%s' still owns a supervised process group", name);
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_ERR_CONFLICT,
                                  mgr->last_error);
            return NX_ERR_CONFLICT;
        }
        note_start_request(requested, source);
    }
    err = nx_service_graph_plan(&mgr->graph, name, &plan, &diag);
    if (err != NX_OK) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s", nx_unit_diag_message(&diag));
        if (requested != NULL) {
            start_failed_target(mgr, name);
        }
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, err, nx_unit_diag_message(&diag));
        return err;
    }
    if (runtime_context && nx_mgr_stop_conflicts_async(mgr, &plan)) {
        if (requested != NULL) {
            requested->conflict_start_pending = true;
            requested->explicit_active = true;
            requested->release_pending = false;
        }
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                              "start queued behind conflict stop");
        return NX_OK;
    }
    err = nx_mgr_stop_conflicts(mgr, &plan);
    if (err != NX_OK) {
        if (requested != NULL) {
            start_failed_target(mgr, name);
        }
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
    err = nx_mgr_enqueue_start_plan(mgr, &plan, name, true, NULL);
    if (err != NX_OK) {
        start_failed_target(mgr, name);
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, err, mgr->last_error);
        return err;
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK, "start queued");
    return NX_OK;
}

unsigned nx_mgr_pending_starts_step(nx_manager *mgr)
{
    unsigned changed = 0;
    size_t i;

    for (i = 0; i < mgr->count; i++) {
        nx_service *svc = &mgr->services[i];
        nx_start_plan plan;
        nx_unit_diag diag;
        nx_error err;

        if (!svc->conflict_start_pending) {
            continue;
        }
        err = nx_service_graph_plan(&mgr->graph, svc->unit.name, &plan, &diag);
        if (err != NX_OK) {
            svc->conflict_start_pending = false;
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s",
                           nx_unit_diag_message(&diag));
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, svc->unit.name, err,
                                  mgr->last_error);
            start_failed_target(mgr, svc->unit.name);
            changed++;
            continue;
        }
        if (nx_mgr_stop_conflicts_async(mgr, &plan)) {
            continue;
        }
        svc->conflict_start_pending = false;
        svc->explicit_active = true;
        svc->release_pending = false;
        nx_lifecycle_set_target(&svc->life, NX_TARGET_STARTED);
        err = nx_mgr_enqueue_start_plan(mgr, &plan, svc->unit.name, true, NULL);
        if (err != NX_OK) {
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, svc->unit.name, err,
                                  mgr->last_error);
            start_failed_target(mgr, svc->unit.name);
        } else {
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, svc->unit.name, NX_OK,
                                  "start queued after conflict stopped");
        }
        changed++;
    }
    return changed;
}

nx_error nx_manager_start_async(nx_manager *mgr, const char *name,
                                nx_activation_reason source)
{
    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    return start_async_internal(mgr, name, source, mgr->in_poll);
}

nx_error nx_manager_start_runtime_async(nx_manager *mgr, const char *name,
                                        nx_activation_reason source)
{
    return start_async_internal(mgr, name, source, true);
}

nx_error nx_manager_start_from(nx_manager *mgr, const char *name,
                               nx_activation_reason source)
{
    nx_error err;
    nx_service_state state;
    uint64_t baseline_job_id;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    baseline_job_id = mgr->job_seq;
    err = start_async_internal(mgr, name, source, false);
    if (err != NX_OK || mgr->in_poll) {
        return err;
    }
    if (nx_manager_state(mgr, name) == NX_SERVICE_STOPPING) {
        return NX_OK; /* queued behind the in-flight stop */
    }
    err = nx_mgr_wait_service_jobs(mgr, name, 0, baseline_job_id);
    if (err == NX_ERR_TIMEOUT) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "start of '%s' timed out in job queue", name);
        return err;
    }
    state = nx_manager_state(mgr, name);
    if (state == NX_SERVICE_RUNNING) {
        return NX_OK;
    }
    if (state == NX_SERVICE_STARTING) {
        return NX_OK; /* an already-observable in-flight start */
    }
    return NX_ERR_IO;
}

nx_error nx_manager_start(nx_manager *mgr, const char *name)
{
    return nx_manager_start_from(mgr, name, NX_ACTIVATION_EXPLICIT);
}

nx_error nx_manager_start_all(nx_manager *mgr)
{
    nx_start_plan plan;
    nx_unit_diag diag;
    size_t i;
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
    err = nx_mgr_enqueue_start_plan(mgr, &plan, NULL, false, NULL);
    if (err != NX_OK) {
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, NULL, err, mgr->last_error);
        return err;
    }
    /* Only claim every unit once the plan has a job. A rejected start-all must
     * not leave targets STARTED with no owner to advance them. */
    for (i = 0; i < mgr->count; i++) {
        mgr->services[i].explicit_active = true;
        mgr->services[i].release_pending = false;
        mgr->services[i].activation_sources |= NX_ACTIVATION_EXPLICIT;
        nx_lifecycle_set_target(&mgr->services[i].life, NX_TARGET_STARTED);
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, NULL, NX_OK, "start all queued");
    err = nx_mgr_wait_jobs(mgr, 0);
    if (err == NX_OK) {
        for (i = 0; i < mgr->count; i++) {
            if (nx_lifecycle_state(&mgr->services[i].life) != NX_SERVICE_RUNNING) {
                (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                               "not every unit reached RUNNING");
                err = NX_ERR_IO;
                break;
            }
        }
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, NULL, err,
                          err == NX_OK ? "started all" : mgr->last_error);
    return err;
}
