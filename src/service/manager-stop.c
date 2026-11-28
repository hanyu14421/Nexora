#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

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
                nx_error err = nx_manager_stop(mgr, other->unit.name);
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
                nx_error err = nx_manager_stop(mgr, other->unit.name);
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

static void stop_sleep(void)
{
    struct timespec ts = {0, 10L * 1000L * 1000L};
    (void)nanosleep(&ts, NULL);
}

static bool exec_stop_clear(const nx_proc *helper)
{
    return !helper->active && helper->reaped && helper->containment == NULL &&
           !nx_proc_group_alive(helper);
}

/* Wait for the manager-owned ExecStop helper. The helper record lives in
 * nx_service, so an expired window returns NX_ERR_IO but never drops the pid,
 * process group or containment ownership. */
static nx_error exec_stop_wait(nx_service *svc, uint64_t deadline)
{
    nx_proc *helper = &svc->exec_stop;
    uint64_t cleanup_deadline;

    while (nx_mgr_now_ms() < deadline) {
        if (helper->active) {
            (void)nx_proc_poll(helper);
        }
        if (!nx_proc_group_alive(helper)) {
            break;
        }
        stop_sleep();
    }
    if (nx_proc_group_alive(helper)) {
        (void)nx_proc_signal(helper, SIGKILL);
        cleanup_deadline = nx_mgr_now_ms() + 2000u;
        while (nx_mgr_now_ms() < cleanup_deadline && nx_proc_group_alive(helper)) {
            if (helper->active) {
                (void)nx_proc_poll(helper);
            }
            stop_sleep();
        }
    }
    if (helper->active) {
        (void)nx_proc_poll(helper);
    }
    if (nx_proc_group_alive(helper) || helper->active) {
        return NX_ERR_IO;
    }
    cleanup_deadline = nx_mgr_now_ms() + 2000u;
    for (;;) {
        nx_proc_reap(helper);
        if (exec_stop_clear(helper)) {
            return NX_OK;
        }
        if (nx_mgr_now_ms() >= cleanup_deadline) {
            return NX_ERR_IO;
        }
        stop_sleep();
    }
}

static nx_error run_exec_stop(nx_service *svc, uint64_t deadline)
{
    nx_error err;

    if (!svc->exec_stop_active && !svc->exec_stop_ran) {
        nx_proc_spawn_options options;
        nx_mgr_exec_options(&svc->unit, &options);
        nx_proc_init(&svc->exec_stop);
        if (nx_proc_spawn_with_options(svc->unit.exec_stop, &svc->exec_stop,
                                       svc->unit.timeout_stop_sec * 1000u,
                                       &options) != NX_OK) {
            svc->exec_stop_ran = true;
            return NX_OK;
        }
        svc->exec_stop_active = true;
        svc->exec_stop_ran = true;
        svc->exec_stop_kill_sent = false;
        svc->exec_stop_deadline_ms = deadline;
    }
    err = exec_stop_wait(svc, deadline);
    if (err == NX_OK) {
        svc->exec_stop_active = false;
    }
    return err;
}

static nx_error stop_one(nx_manager *mgr, nx_service *svc)
{
    uint64_t deadline;

    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPED) {
        svc->restart_pending = false;
        return NX_OK;
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_FAILED && !svc->has_proc) {
        svc->restart_pending = false;
        (void)nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "reset");
        return NX_OK;
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING) {
        /* fall through and wait for it */
    } else if (!nx_mgr_set_state(svc, NX_SERVICE_STOPPING, "stopping")) {
        return NX_ERR_INTERNAL;
    }
    svc->restart_pending = false;
    if (!nx_mgr_reload_abort(svc)) {
        return NX_ERR_IO;
    }
    deadline = nx_mgr_now_ms() + (uint64_t)svc->unit.timeout_stop_sec * 1000u;
    svc->stop_deadline_ms = deadline;
    if (svc->unit.has_exec_stop &&
        (svc->has_proc || svc->unit.kind == NX_UNIT_KIND_SCRIPTED) &&
        (!svc->exec_stop_ran || svc->exec_stop_active)) {
        nx_error exec_err = run_exec_stop(svc, deadline);
        if (exec_err != NX_OK) {
            nx_mgr_set_reason(svc, "ExecStop cleanup failed; retaining supervision");
            return exec_err;
        }
    }
    svc->stop_timeout_hit = false;
    if (svc->has_proc) {
        nx_stop_result result = nx_mgr_stop_process(&svc->proc, &svc->has_proc, deadline,
                                                    &svc->stop_timeout_hit);
        if (result == NX_STOP_STILL_ALIVE) {
            nx_mgr_set_reason(svc, "stop timeout, process group still alive");
            return NX_ERR_IO;
        }
        svc->group_kill_sent = false;
        if (svc->stop_timeout_hit) {
            nx_mgr_set_reason(svc, "stop timeout, killing process group");
        }
        if (result == NX_STOP_EXITED) {
            nx_mgr_handle_exit(mgr, svc);
            if (!svc->proc.reaped || svc->proc.containment != NULL) {
                return NX_ERR_IO;
            }
        }
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING) {
        if (svc->fail_after_stop) {
            (void)nx_mgr_set_state(svc, NX_SERVICE_FAILED, "required service failed");
        } else {
            (void)nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "stopped");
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

static bool service_resources_released(const nx_service *svc)
{
    nx_service_state state = nx_lifecycle_state(&svc->life);

    if (state == NX_SERVICE_STARTING || state == NX_SERVICE_RUNNING ||
        state == NX_SERVICE_STOPPING) {
        return false;
    }
    return !svc->has_proc && !svc->exec_stop_active && svc->exec_stop.containment == NULL &&
           !svc->restart_pending;
}

/* Stop every loaded unit that hard-Requires `name`, deepest dependents first.
 * A dependent that cannot release its resources blocks its own Requires
 * target: the caller must not stop the target while a strong dependent still
 * owns a process or cleanup state. */
static nx_error stop_dependents(nx_manager *mgr, const char *name, bool *visited)
{
    size_t i;
    nx_error result = NX_OK;

    for (i = 0; i < mgr->count; i++) {
        nx_service *svc = &mgr->services[i];
        nx_error child_err;
        nx_error stop_err;

        if (visited[i] || nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPED) {
            continue;
        }
        if (!nx_mgr_list_contains((const char *)svc->unit.requires, svc->unit.requires_count, name)) {
            continue;
        }
        visited[i] = true;
        svc->explicit_active = false;
        svc->release_pending = true;
        child_err = stop_dependents(mgr, svc->unit.name, visited);
        if (child_err != NX_OK) {
            if (result == NX_OK) {
                result = child_err;
            }
            continue; /* its own Requires holder did not stop first */
        }
        stop_err = stop_one(mgr, svc);
        if (stop_err != NX_OK || !service_resources_released(svc)) {
            if (result == NX_OK) {
                result = stop_err != NX_OK ? stop_err : NX_ERR_IO;
                (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                               "dependent '%s' did not release its resources; refusing to "
                               "stop '%s'", svc->unit.name, name);
            }
        }
    }
    return result;
}

nx_error nx_mgr_stop_with_release(nx_manager *mgr, const char *name, bool release)
{
    nx_service *svc;
    bool visited[NX_UNIT_MAX] = {false};
    size_t idx;
    nx_error err;
    nx_error dep_err;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    svc = nx_mgr_find_service(mgr, name);
    if (svc == NULL) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "unknown unit '%s'", name);
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_ERR_NOT_FOUND, mgr->last_error);
        return NX_ERR_NOT_FOUND;
    }
    idx = (size_t)(svc - mgr->services);
    visited[idx] = true;
    svc->explicit_active = false;
    svc->release_pending = release;
    svc->release_retry_at_ms = 0;
    svc->start_queued = false;
    nx_lifecycle_set_target(&svc->life, NX_TARGET_STOPPED);
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING) {
        /* The start is already in flight. Record the opposite target and let
         * poll stop it after STARTING -> RUNNING; never fake a STOPPED
         * result for a process that has not been spawned yet. */
        svc->stop_queued = true;
        nx_lifecycle_note(&svc->life, "stop queued behind in-flight start");
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, NX_OK,
                              "stop queued behind in-flight start");
        return NX_OK;
    }
    dep_err = stop_dependents(mgr, name, visited);
    if (dep_err != NX_OK) {
        nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, dep_err,
                              mgr->last_error[0] != '\0' ? mgr->last_error
                                                         : "dependent stop failed");
        return dep_err;
    }
    err = stop_one(mgr, svc);
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, err,
                          err == NX_OK ? "stopped" : mgr->last_error);
    if (release && err == NX_OK && nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPED) {
        svc->release_pending = false;
        nx_mgr_release_unused_dependencies(mgr, name, NULL);
    }
    nx_mgr_drain_outputs(mgr);
    return err;
}

nx_error nx_manager_stop(nx_manager *mgr, const char *name)
{
    return nx_mgr_stop_with_release(mgr, name, true);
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
    nx_error err = NX_OK;

    if (mgr == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_mgr_drain_outputs(mgr);
    if (nx_mgr_stop_instances(mgr) != NX_OK) {
        err = NX_ERR_IO;
    }
    for (i = mgr->count; i > 0; i--) {
        nx_service *svc = &mgr->services[i - 1];
        if (nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPED) {
            if (nx_mgr_stop_with_release(mgr, svc->unit.name, false) != NX_OK) {
                err = NX_ERR_IO;
            }
        }
    }
    return err;
}
