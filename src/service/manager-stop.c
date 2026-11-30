#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"
#include "process_internal.h"

#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

bool nx_mgr_unit_conflicts(const nx_unit *a, const nx_unit *b)
{
    return nx_mgr_list_contains((const char *)a->conflicts, a->conflicts_count, b->name) ||
           nx_mgr_list_contains((const char *)b->conflicts, b->conflicts_count, a->name);
}

/* A conflict can only be ignored when the other unit has reached STOPPED and
 * released every resource. STOPPING, STARTING, FAILED-with-supervision and
 * restart-pending services all still own something; treating them as "not
 * running" is what allowed two mutually exclusive units to overlap. */
static bool conflict_still_owns(const nx_service *svc)
{
    nx_service_state state = nx_lifecycle_state(&svc->life);

    if (state == NX_SERVICE_STOPPED) {
        return false;
    }
    if (state == NX_SERVICE_RUNNING || state == NX_SERVICE_STARTING ||
        state == NX_SERVICE_STOPPING) {
        return true;
    }
    return svc->has_proc || svc->exec_stop_active || svc->restart_pending;
}

static bool plan_contains_index(const nx_start_plan *plan, size_t index)
{
    size_t j;
    for (j = 0; j < plan->count; j++) {
        if (plan->entries[j].index == index) {
            return true;
        }
    }
    return false;
}

nx_error nx_mgr_stop_conflicts(nx_manager *mgr, const nx_start_plan *plan)
{
    size_t i;
    size_t j;

    for (i = 0; i < mgr->count; i++) {
        nx_service *other = &mgr->services[i];
        if (!conflict_still_owns(other) || plan_contains_index(plan, i)) {
            continue;
        }
        for (j = 0; j < plan->count; j++) {
            const nx_unit *u = &mgr->services[plan->entries[j].index].unit;
            if (nx_mgr_unit_conflicts(&other->unit, u)) {
                nx_error err = nx_mgr_stop_with_release(mgr, other->unit.name, false);
                if (err == NX_OK && conflict_still_owns(other)) {
                    err = NX_ERR_IO;
                }
                if (err != NX_OK) {
                    (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                                   "cannot stop conflicting unit '%s': stop did not reach a "
                                   "released state", other->unit.name);
                    return err;
                }
                break;
            }
        }
    }
    return NX_OK;
}

/* Runtime-context variant: queue the conflicting stops and report that one
 * still owns the unit. It never waits for a job, so the socket/timer/IPC poll
 * loop keeps making progress. */
bool nx_mgr_stop_conflicts_async(nx_manager *mgr, const nx_start_plan *plan)
{
    size_t i;
    size_t j;
    bool pending = false;

    for (i = 0; i < mgr->count; i++) {
        nx_service *other = &mgr->services[i];
        if (!conflict_still_owns(other) || plan_contains_index(plan, i)) {
            continue;
        }
        for (j = 0; j < plan->count; j++) {
            if (nx_mgr_unit_conflicts(&other->unit,
                                      &mgr->services[plan->entries[j].index].unit)) {
                pending = true;
                if (!other->stop_queued &&
                    nx_lifecycle_state(&other->life) != NX_SERVICE_STOPPING) {
                    (void)nx_mgr_stop_with_release_async(mgr, other->unit.name, false);
                }
                break;
            }
        }
    }
    return pending;
}

nx_error nx_mgr_stop_conflicts_units(nx_manager *mgr, const nx_unit *units, size_t count,
                                     const nx_start_plan *plan)
{
    size_t i;
    size_t j;

    for (i = 0; i < mgr->count; i++) {
        nx_service *other = &mgr->services[i];
        if (!conflict_still_owns(other) || plan_contains_index(plan, i)) {
            continue;
        }
        for (j = 0; j < plan->count; j++) {
            if (plan->entries[j].index < count &&
                nx_mgr_unit_conflicts(&other->unit, &units[plan->entries[j].index])) {
                nx_error err = nx_mgr_stop_with_release(mgr, other->unit.name, false);
                if (err == NX_OK && conflict_still_owns(other)) {
                    err = NX_ERR_IO;
                }
                if (err != NX_OK) {
                    (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                                   "cannot stop conflicting unit '%s': stop did not reach a "
                                   "released state", other->unit.name);
                    return err;
                }
                break;
            }
        }
    }
    return NX_OK;
}

static _Atomic(nx_mgr_exec_stop_kill_hook) exec_kill_hook;

void nx_mgr_set_exec_stop_kill_hook(nx_mgr_exec_stop_kill_hook hook)
{
    atomic_store(&exec_kill_hook, hook);
}

static void begin_async_stop(nx_service *svc)
{
    svc->exec_stop_active = false;
    svc->group_kill_sent = false;
    svc->stop_timeout_hit = false;
    svc->stop_deadline_ms = nx_mgr_now_ms() + (uint64_t)svc->unit.timeout_stop_sec * 1000u;
    if (svc->has_proc) {
        (void)nx_proc_signal(&svc->proc, SIGTERM);
    }
}

bool nx_mgr_exec_stop_step(nx_service *svc)
{
    nx_proc *helper = &svc->exec_stop;
    uint64_t now = nx_mgr_now_ms();

    if (!svc->exec_stop_active) {
        return false;
    }
    if (helper->active) {
        (void)nx_proc_poll(helper);
    }
    if (nx_proc_group_alive(helper)) {
        nx_error kill_err;
        if (now < svc->exec_stop_deadline_ms) {
            return false;
        }
        if (svc->exec_stop_kill_sent) {
            nx_mgr_set_reason(svc, "ExecStop cleanup failed; retaining supervision");
            return false;
        }
        {
            nx_mgr_exec_stop_kill_hook hook = atomic_load(&exec_kill_hook);
            kill_err = hook != NULL ? hook(helper) : nx_proc_signal(helper, SIGKILL);
        }
        if (kill_err != NX_OK) {
            nx_mgr_set_reason(svc, "ExecStop SIGKILL failed; will retry");
            return false;
        }
        svc->exec_stop_kill_sent = true;
        svc->exec_stop_deadline_ms = now + 2000u;
        nx_mgr_set_reason(svc, "ExecStop timeout, SIGKILL sent; retaining supervision");
        return true;
    }
    nx_proc_reap(helper);
    if (helper->reaped && helper->containment == NULL) {
        begin_async_stop(svc);
        return true;
    }
    if (helper->reaped) {
        nx_mgr_set_reason(svc, "ExecStop containment cleanup failed; retaining supervision");
        return false;
    }
    if (!svc->exec_stop_kill_sent) {
        svc->exec_stop_kill_sent = true;
        svc->exec_stop_deadline_ms = now + 2000u;
        return true;
    }
    if (now >= svc->exec_stop_deadline_ms) {
        nx_mgr_set_reason(svc, "ExecStop cleanup failed; retaining supervision");
    }
    return false;
}

static nx_error start_exec_stop(nx_service *svc, uint64_t deadline)
{
    if (!svc->unit.has_exec_stop || svc->exec_stop_active ||
        (svc->exec_stop_ran && svc->exec_stop.containment == NULL)) {
        return NX_OK;
    }
    if (!svc->exec_stop_ran) {
        nx_proc_spawn_options options;
        nx_error spawn_err;
        nx_mgr_exec_options(&svc->unit, &options);
        nx_proc_init(&svc->exec_stop);
        spawn_err = nx_proc_spawn_with_options(svc->unit.exec_stop, &svc->exec_stop,
                                               svc->unit.timeout_stop_sec * 1000u, &options);
        if (spawn_err != NX_OK) {
            /* ExecStop could not be started at all. Do not pretend cleanup ran:
             * continue to SIGTERM/group supervision, but remember that this stop
             * is degraded so the final state is FAILED rather than STOPPED. */
            svc->exec_stop_ran = true;
            svc->fail_after_stop = true;
            nx_mgr_set_reason(svc, "ExecStop spawn failed; continuing without cleanup");
            return NX_OK;
        }
        svc->exec_stop_active = true;
        svc->exec_stop_ran = true;
        svc->exec_stop_kill_sent = false;
        svc->exec_stop_deadline_ms = deadline;
    }
    return NX_OK;
}

/* One non-blocking step of a service stop. Process exit and timeout SIGKILL
 * are handled by the normal poll loop; this function only starts the
 * transition, waits for the manager-owned ExecStop helper, and finalizes when
 * no process or helper remains. */
nx_error nx_mgr_stop_step(nx_manager *mgr, nx_service *svc, bool *done)
{
    uint64_t now = nx_mgr_now_ms();

    (void)mgr;

    *done = false;
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPED) {
        svc->restart_pending = false;
        *done = true;
        return NX_OK;
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_FAILED && !svc->has_proc &&
        !svc->exec_stop_active) {
        svc->restart_pending = false;
        (void)nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "reset");
        *done = true;
        return NX_OK;
    }
    if (nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPING) {
        uint64_t deadline;
        if (!nx_mgr_set_state(svc, NX_SERVICE_STOPPING, "stopping")) {
            return NX_ERR_INTERNAL;
        }
        svc->restart_pending = false;
        deadline = now + (uint64_t)svc->unit.timeout_stop_sec * 1000u;
        svc->stop_deadline_ms = deadline;
        svc->stop_timeout_hit = false;
        svc->stop_signaled = false;
        svc->group_kill_sent = false;
        /* STOPPING is entered before ExecReload cleanup so a cleanup failure
         * remains visible and retryable instead of reverting to RUNNING.
         * nx_mgr_reload_step() at the top of poll advances the helper; this
         * function only observes it and never blocks. */
        if (svc->reload_active) {
            return NX_OK;
        }
        if (start_exec_stop(svc, deadline) != NX_OK) {
            return NX_ERR_IO;
        }
        if (!svc->exec_stop_active && svc->has_proc) {
            (void)nx_proc_signal(&svc->proc, SIGTERM);
            svc->stop_signaled = true;
        }
        return NX_OK;
    }
    if (svc->reload_active) {
        if (!nx_proc_group_alive(&svc->reload) && svc->reload.exited &&
            !svc->reload.reaped) {
            nx_mgr_set_reason(svc, "ExecReload reap failed; retaining supervision");
            return NX_ERR_IO;
        }
        if (now >= svc->stop_deadline_ms + 3000u) {
            nx_mgr_set_reason(svc, "ExecReload cleanup timeout; retaining supervision");
            return NX_ERR_IO;
        }
        return NX_OK;
    }
    if (svc->stop_deadline_ms == 0) {
        svc->stop_deadline_ms = now + (uint64_t)svc->unit.timeout_stop_sec * 1000u;
        svc->stop_timeout_hit = false;
        svc->group_kill_sent = false;
    }
    if (svc->exec_stop_active) {
        return NX_OK; /* poll owns nx_mgr_exec_stop_step() */
    }
    if (svc->has_proc && !svc->stop_signaled) {
        (void)nx_proc_signal(&svc->proc, SIGTERM);
        svc->stop_signaled = true;
    }
    if (svc->exec_stop.containment != NULL) {
        if (now >= svc->stop_deadline_ms + 3000u) {
            nx_mgr_set_reason(svc, "ExecStop containment cleanup did not complete");
            return NX_ERR_IO;
        }
        return NX_OK;
    }
    if (svc->has_proc) {
        if (now >= svc->stop_deadline_ms + 3000u) {
            /* The group still has a live member after SIGKILL. This is the
             * uninterruptible (D-state) or otherwise unkillable case: keeping
             * the service in STOPPING forever hides a terminal stop failure
             * and blocks every stop job. Converge the lifecycle to FAILED,
             * retain the process/containment ownership and let the normal
             * poll reap it if the kernel eventually releases it. */
            nx_mgr_set_reason(svc, "stop did not quiesce; process unkillable; "
                                   "retaining supervision");
            if (nx_mgr_set_state(svc, NX_SERVICE_FAILED,
                                 "stop failed: process remains unkillable")) {
                svc->fail_after_stop = true;
                *done = true;
                return NX_ERR_IO;
            }
        }
        return NX_OK;
    }
    if (svc->fail_after_stop) {
        (void)nx_mgr_set_state(svc, NX_SERVICE_FAILED, "required service failed");
    } else {
        (void)nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "stopped");
    }
    *done = true;
    return NX_OK;
}

nx_error nx_mgr_stop_with_release_async(nx_manager *mgr, const char *name, bool release)
{
    nx_service *svc;
    nx_error err;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    svc = nx_mgr_find_service(mgr, name);
    if (svc == NULL) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "unknown unit '%s'", name);
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_ERR_NOT_FOUND, mgr->last_error);
        return NX_ERR_NOT_FOUND;
    }
    svc->explicit_active = false;
    svc->conflict_start_pending = false;
    svc->release_pending = release;
    svc->release_retry_at_ms = 0;
    svc->start_queued = false;
    nx_lifecycle_set_target(&svc->life, NX_TARGET_STOPPED);
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING) {
        svc->stop_queued = true;
        nx_lifecycle_note(&svc->life, "stop queued behind in-flight start");
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                              "stop queued behind in-flight start");
        return NX_OK;
    }
    {
        size_t idx = (size_t)(svc - mgr->services);
        if (idx < mgr->count && nx_lifecycle_state(&svc->life) != NX_SERVICE_RUNNING &&
            nx_mgr_start_job_covers(mgr, idx)) {
            /* An async start may be queued but not yet stepped; a stop
             * request must not overtake it with a STOPPED-only no-op job. */
            svc->stop_queued = true;
            nx_lifecycle_note(&svc->life, "stop queued behind queued start job");
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                                  "stop queued behind start job");
            return NX_OK;
        }
    }
    err = nx_mgr_enqueue_stop(mgr, name, release);
    if (err != NX_OK) {
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, err, mgr->last_error);
        return err;
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK, "stop queued");
    return NX_OK;
}

nx_error nx_mgr_stop_with_release(nx_manager *mgr, const char *name, bool release)
{
    nx_service *svc;
    nx_error err;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    err = nx_mgr_stop_with_release_async(mgr, name, release);
    if (err != NX_OK || mgr->in_poll) {
        return err;
    }
    svc = nx_mgr_find_service(mgr, name);
    if (svc != NULL && nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING) {
        return NX_OK; /* the target queue applies the stop after readiness */
    }
    err = nx_mgr_wait_jobs(mgr, 0);
    if (err == NX_ERR_TIMEOUT) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "stop of '%s' timed out in job queue", name);
        return err;
    }
    svc = nx_mgr_find_service(mgr, name);
    if (svc == NULL || nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPED) {
        if (svc != NULL && svc->proc.identity_lost) {
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                           "process-group identity lost for '%s'; cannot stop safely", name);
        } else if (svc != NULL && nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING) {
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                           "stop of '%s' did not complete", name);
        }
        return NX_ERR_IO;
    }
    nx_mgr_drain_outputs(mgr);
    return NX_OK;
}

nx_error nx_manager_stop(nx_manager *mgr, const char *name)
{
    return nx_mgr_stop_with_release(mgr, name, true);
}

nx_error nx_manager_stop_async(nx_manager *mgr, const char *name)
{
    return nx_mgr_stop_with_release_async(mgr, name, true);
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
        err = nx_mgr_stop_with_release_async(mgr, name, false);
        if (err == NX_OK) {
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
    nx_error err = nx_mgr_stop_with_release(mgr, name, false);
    nx_error start_err;

    if (err != NX_OK) {
        return err;
    }
    start_err = nx_manager_start(mgr, name);
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, start_err,
                          start_err == NX_OK ? "restarted" : mgr->last_error);
    return start_err;
}

nx_error nx_manager_shutdown(nx_manager *mgr)
{
    size_t i;

    if (mgr == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* Once ordinary shutdown begins, Timer close requests are refused: only
     * the final forced-close path may mutate producer/token state. */
    mgr->timer_shutdown_active = true;
    nx_mgr_drain_outputs(mgr);
    if (nx_mgr_stop_instances(mgr) != NX_OK) {
        return NX_ERR_IO;
    }
    for (i = mgr->count; i > 0; i--) {
        nx_service *svc = &mgr->services[i - 1];
        if (nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPED &&
            nx_mgr_stop_with_release(mgr, svc->unit.name, false) != NX_OK) {
            /* Stop one unit at a time: the bounded job queue must not be
             * exhausted by a shutdown with more units than queue slots. */
            return NX_ERR_IO;
        }
    }
    for (i = 0; i < mgr->count; i++) {
        if (nx_lifecycle_state(&mgr->services[i].life) != NX_SERVICE_STOPPED) {
            return NX_ERR_IO;
        }
    }
    /* A stopped service table is not sufficient if spawn-abort cleanup still
     * owns a child or containment object. Keep the manager alive so poll() can
     * retry that cleanup; callers must not reinitialize this storage yet. */
    (void)nx_proc_pending_cleanup_step();
    if (nx_proc_pending_cleanup_count() != 0) {
        (void)snprintf(mgr->cleanup_error, sizeof(mgr->cleanup_error),
                       "pending child/containment cleanup remains; manager lifetime retained");
        return NX_ERR_IO;
    }
    mgr->cleanup_error[0] = '\0';
    nx_mgr_drain_outputs(mgr);
    /* Irreversible final teardown: no Timer may keep a producer generation or
     * token alive across this manager incarnation. */
    nx_mgr_close_all_timer_producers_for_shutdown(mgr);
    return NX_OK;
}
