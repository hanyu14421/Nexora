#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* A scripted start command is a readiness transaction, not a daemon. Wait
 * for its exit inside the start request so dependents never start against
 * a merely STARTING script. STOPPING remains observable, but a stop cannot
 * interleave with this bounded transaction because the manager is single-
 * threaded; the target queue still records an opposite request for later. */
static nx_error wait_scripted_start(nx_manager *mgr, nx_service *svc)
{
    uint64_t deadline = nx_mgr_now_ms() + (uint64_t)svc->unit.timeout_start_sec * 1000u;

    while (nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING && svc->has_proc) {
        struct timespec pause = {0, 5 * 1000 * 1000};
        uint64_t now = nx_mgr_now_ms();

        if (nx_proc_poll(&svc->proc) || svc->proc.exited) {
            uint64_t kill_deadline = now + 2000u;
            while (nx_proc_group_alive(&svc->proc) && nx_mgr_now_ms() < kill_deadline) {
                (void)nx_mgr_kill_process_group(&svc->proc);
                (void)nanosleep(&pause, NULL);
            }
            nx_mgr_handle_exit(mgr, svc);
            break;
        }
        if (now >= deadline) {
            (void)nx_mgr_kill_process_group(&svc->proc);
            while (nx_proc_group_alive(&svc->proc) && nx_mgr_now_ms() < now + 2000u) {
                (void)nanosleep(&pause, NULL);
            }
            nx_mgr_handle_exit(mgr, svc);
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                           "startup command of '%s' timed out", svc->unit.name);
            return NX_ERR_TIMEOUT;
        }
        (void)nanosleep(&pause, NULL);
    }
    if (nx_lifecycle_state(&svc->life) != NX_SERVICE_RUNNING) {
        if (mgr->last_error[0] == '\0') {
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                           "startup command of '%s' failed", svc->unit.name);
        }
        return NX_ERR_IO;
    }
    return NX_OK;
}

nx_error nx_mgr_start_unit(nx_manager *mgr, nx_service *svc)
{
    nx_proc proc;

    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING || nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING) {
        return NX_OK;
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "unit '%s' is stopping",
                       svc->unit.name);
        return NX_ERR_CONFLICT;
    }
    if (svc->has_proc) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "unit '%s' still has a supervised process group", svc->unit.name);
        return NX_ERR_CONFLICT;
    }
    /* Last line of defence: no caller may spawn a unit while a mutually
     * exclusive unit still owns a process, containment or pending stop. */
    {
        size_t i;
        for (i = 0; i < mgr->count; i++) {
            nx_service *other = &mgr->services[i];
            if (other == svc || !nx_mgr_unit_conflicts(&svc->unit, &other->unit)) {
                continue;
            }
            if (nx_lifecycle_state(&other->life) == NX_SERVICE_STOPPED &&
                !other->has_proc && !other->exec_stop_active && !other->restart_pending) {
                continue;
            }
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                           "unit '%s' conflicts with unit '%s' which has not released its "
                           "resources", svc->unit.name, other->unit.name);
            return NX_ERR_CONFLICT;
        }
    }
    if (!nx_mgr_set_state(svc, NX_SERVICE_STARTING, "starting")) {
        return NX_ERR_INTERNAL;
    }
    svc->start_queued = false;
    svc->stop_queued = false;
    svc->release_pending = false;
    svc->release_retry_at_ms = 0;
    nx_lifecycle_set_target(&svc->life, NX_TARGET_STARTED);
    svc->restart_pending = false;
    svc->stop_timeout_hit = false;
    svc->fail_after_stop = false;
    svc->group_kill_sent = false;
    if (svc->unit.kind == NX_UNIT_KIND_INTERNAL || svc->unit.kind == NX_UNIT_KIND_GROUP) {
        nx_mgr_clear_activation(svc);
        (void)nx_output_drain(mgr, &svc->output, "service", svc->unit.name, 0);
        nx_output_close(&svc->output);
        (void)nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "ready (no process)");
        svc->last_exit_code = -1;
        svc->last_signal = 0;
        return NX_OK;
    }
    {
        nx_fd_plan plan = nx_fd_plan_from_packet(&svc->activation);
        nx_proc_spawn_options options;
        nx_error spawn_err;
        int child_stdout = -1;
        int child_stderr = -1;

        (void)nx_output_drain(mgr, &svc->output, "service", svc->unit.name, 0);
        nx_output_close(&svc->output);
        if (nx_output_enabled(mgr)) {
            (void)nx_output_open(&svc->output, -1, &child_stdout, &child_stderr, -1);
        }
        nx_mgr_exec_options(&svc->unit, &options);
        spawn_err = nx_proc_spawn_plan_streams(
            svc->unit.exec_start, &proc, svc->unit.timeout_start_sec * 1000u, &plan,
            child_stdout, child_stderr, svc->unit.run_in_cgroup, &options);
        if (child_stdout >= 0) {
            (void)close(child_stdout);
        }
        if (child_stderr >= 0) {
            (void)close(child_stderr);
        }
        nx_mgr_clear_activation(svc);
        if (spawn_err != NX_OK) {
            char why[64];
            nx_output_close(&svc->output);
            (void)snprintf(why, sizeof(why), "%s",
                           spawn_err == NX_ERR_TIMEOUT ? "start timeout" : "exec failed");
            (void)nx_mgr_set_state(svc, NX_SERVICE_FAILED, why);
            nx_mgr_propagate_failure(mgr, svc);
            return spawn_err;
        }
        svc->output.pid = proc.pid;
    }
    svc->proc = proc;
    svc->has_proc = true;
    svc->exec_stop_ran = false;
    svc->exec_stop_active = false;
    svc->last_exit_code = -1;
    svc->last_signal = 0;
    if (svc->unit.kind == NX_UNIT_KIND_SCRIPTED) {
        nx_mgr_set_reason(svc, "waiting for startup command to exit");
        return wait_scripted_start(mgr, svc);
    }
    (void)nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "running");
    return NX_OK;
}

bool nx_mgr_required_dep_unavailable(const nx_manager *mgr, const nx_unit *unit,
                                     char *dep_name, size_t cap)
{
    size_t i;

    for (i = 0; i < unit->requires_count; i++) {
        const nx_service *dep;
        if (strcmp(unit->requires[i], unit->name) == 0) {
            continue;
        }
        dep = nx_manager_find_const(mgr, unit->requires[i]);
        if (dep == NULL || (nx_lifecycle_state(&dep->life) != NX_SERVICE_RUNNING &&
                            nx_lifecycle_state(&dep->life) != NX_SERVICE_STARTING)) {
            (void)snprintf(dep_name, cap, "%s", unit->requires[i]);
            return true;
        }
    }
    return false;
}

/* Conflicts= units can never be brought up in one plan: the per-unit spawn
 * guard would catch the second one only after the first already started, so
 * reject the whole plan before any state change. */
static nx_error plan_check_conflicts(nx_manager *mgr, const nx_start_plan *plan,
                                     size_t service_count)
{
    size_t a;
    size_t b;

    for (a = 0; a < plan->count; a++) {
        if (plan->entries[a].index >= service_count) {
            continue;
        }
        for (b = a + 1; b < plan->count; b++) {
            nx_service *x;
            nx_service *y;
            if (plan->entries[b].index >= service_count) {
                continue;
            }
            x = &mgr->services[plan->entries[a].index];
            y = &mgr->services[plan->entries[b].index];
            if (nx_mgr_unit_conflicts(&x->unit, &y->unit)) {
                (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                               "start plan contains conflicting units '%s' and '%s'",
                               x->unit.name, y->unit.name);
                return NX_ERR_CONFLICT;
            }
        }
    }
    return NX_OK;
}

nx_error nx_mgr_run_plan(nx_manager *mgr, const nx_start_plan *plan, size_t service_count,
                         const char *target, bool require_target, unsigned *failed)
{
    size_t lv;
    size_t i;
    nx_error plan_err;

    plan_err = plan_check_conflicts(mgr, plan, service_count);
    if (plan_err != NX_OK) {
        return plan_err;
    }
    for (lv = 0; lv < plan->level_count; lv++) {
        for (i = 0; i < plan->count; i++) {
            nx_service *svc;
            char dep_name[NX_UNIT_NAME_MAX];

            if (plan->entries[i].level != lv || plan->entries[i].index >= service_count) {
                continue;
            }
            svc = &mgr->services[plan->entries[i].index];
            if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING || nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING) {
                continue;
            }
            if (nx_mgr_required_dep_unavailable(mgr, &svc->unit, dep_name, sizeof(dep_name))) {
                char why[128];
                (void)snprintf(why, sizeof(why), "required unit '%s' is not running", dep_name);
                if (nx_lifecycle_state(&svc->life) == NX_SERVICE_FAILED) {
                    nx_mgr_set_reason(svc, why);
                } else {
                    (void)nx_mgr_set_state(svc, NX_SERVICE_FAILED, why);
                }
                (*failed)++;
                continue;
            }
            if (nx_mgr_start_unit(mgr, svc) != NX_OK) {
                (*failed)++;
            }
        }
    }
    if (target != NULL) {
        nx_service *svc = nx_mgr_find_service(mgr, target);
        if (svc == NULL ||
            (require_target && nx_lifecycle_state(&svc->life) != NX_SERVICE_RUNNING &&
             !(svc->unit.kind == NX_UNIT_KIND_SCRIPTED &&
               nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING))) {
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "unit '%s' is not running",
                           target);
            return NX_ERR_IO;
        }
    }
    return *failed == 0 ? NX_OK : NX_ERR_IO;
}

nx_error nx_mgr_start_dependency_closure_for(nx_manager *mgr, const nx_unit *overlay,
                                             nx_instance *lease_owner)
{
    nx_unit units[NX_UNIT_MAX];
    nx_start_plan plan;
    nx_unit_diag diag;
    nx_error err;
    unsigned failed = 0;
    size_t i;
    char dep_name[NX_UNIT_NAME_MAX];

    if (mgr == NULL || overlay == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr->count >= NX_UNIT_MAX) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "cannot schedule transient handler: unit table is full");
        return NX_ERR_CONFLICT;
    }
    for (i = 0; i < mgr->count; i++) {
        units[i] = mgr->services[i].unit;
    }
    units[mgr->count] = *overlay;
    err = nx_dependency_plan_from_index(units, mgr->count + 1, mgr->count, &plan, &diag);
    if (err != NX_OK) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s",
                       nx_unit_diag_message(&diag));
        return err;
    }
    err = nx_mgr_stop_conflicts_units(mgr, units, mgr->count + 1, &plan);
    if (err != NX_OK) {
        return err;
    }
    nx_mgr_acquire_instance_leases(mgr, lease_owner, &plan, mgr->count);
    err = nx_mgr_run_plan(mgr, &plan, mgr->count, NULL, false, &failed);
    if (err == NX_OK &&
        nx_mgr_required_dep_unavailable(mgr, overlay, dep_name, sizeof(dep_name))) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "instance dependency '%s' is not running", dep_name);
        err = NX_ERR_IO;
    }
    if (err != NX_OK) {
        /* A partial closure must not leave dependencies without an owner. */
        nx_mgr_release_instance_leases(mgr, lease_owner);
        return err;
    }
    return NX_OK;
}
