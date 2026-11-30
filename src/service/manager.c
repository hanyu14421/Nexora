#define _POSIX_C_SOURCE 200809L

#include "nexora/service/manager.h"
#include "nexora/config/unit_syntax.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "manager_internal.h"
#include "process_internal.h"
#include "nexora/service/dependency.h"

#define NX_GROUP_KILL_MAX_ATTEMPTS 3u

/* Distinguishes a reloaded manager from the previous lifetime even when the
 * same nx_manager storage and service names are reused. The manager is
 * single-threaded, so allocation is intentionally local and lock-free. */
static uint64_t nx_manager_incarnation_next = 1;

nx_service *nx_mgr_find_service(nx_manager *mgr, const char *name)
{
    size_t i;

    if (mgr == NULL || name == NULL) {
        return NULL;
    }
    for (i = 0; i < mgr->count; i++) {
        if (strcmp(mgr->services[i].unit.name, name) == 0) {
            return &mgr->services[i];
        }
    }
    return NULL;
}

void nx_manager_init(nx_manager *mgr)
{
    size_t i;

    if (mgr == NULL) {
        return;
    }
    memset(mgr, 0, sizeof(*mgr));
    mgr->incarnation = nx_manager_incarnation_next;
    if (nx_manager_incarnation_next != UINT64_MAX) {
        nx_manager_incarnation_next++;
    }
    for (i = 0; i < NX_UNIT_MAX; i++) {
        nx_output_init(&mgr->services[i].output);
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        nx_output_init(&mgr->instances[i].output);
    }
    nx_mgr_jobs_init(mgr);
}

/* A manager may be reinitialized only after every object from its previous
 * lifetime has relinquished process, descriptor, job and containment ownership.
 * This is deliberately a check, not an implicit shutdown: a failed stop must
 * leave the old manager intact and supervising its resources. */
static bool nx_manager_reinitialize_safe(const nx_manager *mgr)
{
    size_t i;

    if (mgr->in_poll || nx_mgr_jobs_active(mgr) != 0 ||
        mgr->instance_count != 0 || nx_manager_instance_count(mgr) != 0 ||
        nx_proc_pending_cleanup_count() != 0) {
        return false;
    }
    for (i = 0; i < mgr->count; i++) {
        const nx_service *svc = &mgr->services[i];

        if (nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPED ||
            svc->has_proc || svc->proc.active || svc->proc.containment != NULL ||
            svc->exec_stop_active || svc->exec_stop.active ||
            svc->exec_stop.containment != NULL || svc->reload_active ||
            svc->reload.active || svc->reload.containment != NULL ||
            svc->restart_pending || svc->start_queued || svc->stop_queued ||
            svc->release_pending || svc->conflict_start_pending ||
            svc->transient_leases != 0 || svc->activation.fd_count != 0) {
            return false;
        }
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        const nx_instance *inst = &mgr->instances[i];

        if (inst->active || inst->has_proc || inst->proc.active ||
            inst->proc.containment != NULL || inst->connection.fd_count != 0 ||
            inst->lease_count != 0) {
            return false;
        }
    }
    return true;
}

nx_error nx_manager_load_dir(nx_manager *mgr, const char *dir, nx_unit_diag *diag)
{
    nx_unit units[NX_UNIT_MAX];
    size_t count = 0;
    size_t i;
    nx_error err;
    nx_event_hook event_hook;
    void *event_ctx;
    nx_log_sink *log;
    uint64_t request_id;
    uint64_t request_seq;

    if (mgr == NULL || dir == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* Parse first so a bad replacement directory never destroys the currently
     * loaded manager. A live manager is never reset to make reload appear to
     * succeed; the caller must complete nx_manager_shutdown() and release all
     * remaining manager-owned resources first. */
    err = nx_unit_load_dir(dir, units, NX_UNIT_MAX, &count, diag);
    if (err != NX_OK) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s",
                       nx_unit_diag_message(diag));
        return err;
    }
    if (!nx_manager_reinitialize_safe(mgr)) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "cannot reload units while the previous manager lifetime still owns "
                       "services, instances, jobs, descriptors, or process containment");
        return NX_ERR_CONFLICT;
    }

    /* These are externally owned configuration hooks, not old service state.
     * Keep them attached across a clean manager reload. */
    event_hook = mgr->event_hook;
    event_ctx = mgr->event_ctx;
    log = mgr->log;
    request_id = mgr->request_id;
    request_seq = mgr->request_seq;

    nx_mgr_close_outputs(mgr);
    for (i = 0; i < mgr->count; i++) {
        nx_mgr_clear_activation(&mgr->services[i]);
    }
    nx_manager_init(mgr);
    mgr->event_hook = event_hook;
    mgr->event_ctx = event_ctx;
    mgr->log = log;
    mgr->request_id = request_id;
    mgr->request_seq = request_seq;
    for (i = 0; i < count; i++) {
        nx_service *svc = &mgr->services[i];
        memset(svc, 0, sizeof(*svc));
        nx_output_init(&svc->output);
        svc->unit = units[i];
        svc->owner = mgr;
        svc->last_exit_code = -1;
        nx_proc_init(&svc->exec_stop);
        nx_lifecycle_init(&svc->life, NX_SERVICE_STOPPED, nx_mgr_now_ms(), "loaded");
    }
    mgr->count = count;
    err = nx_service_graph_build(&mgr->graph, units, count, diag);
    if (err != NX_OK) {
        mgr->count = 0;
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s",
                       nx_unit_diag_message(diag));
        return err;
    }
    return NX_OK;
}

size_t nx_manager_count(const nx_manager *mgr)
{
    return mgr == NULL ? 0 : mgr->count;
}

nx_service *nx_manager_find(nx_manager *mgr, const char *name)
{
    return nx_mgr_find_service(mgr, name);
}

const nx_service *nx_manager_find_const(const nx_manager *mgr, const char *name)
{
    if (mgr == NULL || name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < mgr->count; i++) {
        if (strcmp(mgr->services[i].unit.name, name) == 0) {
            return &mgr->services[i];
        }
    }
    return NULL;
}

nx_service_state nx_manager_state(const nx_manager *mgr, const char *name)
{
    const nx_service *svc = nx_manager_find_const(mgr, name);

    return svc == NULL ? NX_SERVICE_FAILED : nx_lifecycle_state(&svc->life);
}

bool nx_mgr_list_contains(const char *list, size_t count, const char *name)
{
    size_t i;

    for (i = 0; i < count; i++) {
        if (strcmp(list + i * NX_UNIT_NAME_MAX, name) == 0) {
            return true;
        }
    }
    return false;
}

void nx_mgr_propagate_failure(nx_manager *mgr, const nx_service *failed)
{
    size_t i;
    for (i = 0; i < mgr->count; i++) {
        nx_service *svc = &mgr->services[i];
        nx_service_state state;
        if (svc == failed) {
            continue;
        }
        if (!nx_mgr_list_contains((const char *)svc->unit.requires,
                                  svc->unit.requires_count, failed->unit.name)) {
            continue;
        }
        state = nx_lifecycle_state(&svc->life);
        if (state == NX_SERVICE_FAILED && svc->restart_pending) {
            svc->restart_pending = false;
            nx_mgr_set_reason(svc, "restart canceled: required service failed");
            nx_mgr_propagate_failure(mgr, svc);
            continue;
        }
        if (state != NX_SERVICE_RUNNING) {
            continue;
        }
        if (!nx_mgr_set_state(svc, NX_SERVICE_STOPPING, "required service failed")) {
            continue;
        }
        svc->fail_after_stop = true;
        svc->stop_deadline_ms = nx_mgr_now_ms() + (uint64_t)svc->unit.timeout_stop_sec * 1000u;
        if (svc->has_proc) {
            (void)nx_proc_signal(&svc->proc, SIGTERM);
        }
    }
}

static void schedule_restart(nx_manager *mgr, nx_service *svc, const char *why)
{
    uint64_t now = nx_mgr_now_ms();

    if (!nx_mgr_restart_budget_take(&svc->unit, &svc->restart_count,
                                    &svc->restart_window_start_ms, now)) {
        svc->restart_pending = false;
        (void)nx_mgr_set_state(svc, NX_SERVICE_FAILED, "start limit reached");
        nx_mgr_propagate_failure(mgr, svc);
        return;
    }
    svc->restart_pending = true;
    svc->restart_at_ms = now + (uint64_t)svc->unit.restart_sec * 1000u;
    svc->activation_sources |= NX_ACTIVATION_RESTART;
    nx_lifecycle_set_target(&svc->life, NX_TARGET_STARTED);
    if (!nx_mgr_set_state(svc, NX_SERVICE_FAILED, why)) {
        nx_mgr_set_reason(svc, why);
    }
}

void nx_mgr_handle_exit(nx_manager *mgr, nx_service *svc)
{
    char why[128];
    nx_proc_group_quiescence quiescence;

    (void)nx_output_drain(mgr, &svc->output, "service", svc->unit.name, 0);
    quiescence = nx_proc_group_state(&svc->proc);
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING &&
        (quiescence == NX_PROC_GROUP_LIVE || quiescence == NX_PROC_GROUP_UNKNOWN)) {
        /* Keep the leader zombie unreaped while stopping: its PID anchors the
         * original PGID for scan_fallback(), and reaping it would make
         * nx_proc_group_state() report EMPTY_KERNEL without observing the
         * surviving group members. Poll escalates at the stop deadline. */
        nx_mgr_set_reason(svc, "leader exited; waiting for group quiescence");
        return;
    }
    if (svc->proc.exited) {
        nx_proc_reap(&svc->proc);
    }
    if (!svc->proc.reaped) {
        /* waitpid() failed for something other than ECHILD. Do not release
         * lifecycle ownership or the containment while the leader may still
         * be unreaped; a later poll will retry. */
        nx_mgr_set_reason(svc, "reap failed; retaining supervision");
        return;
    }
    if (svc->proc.containment != NULL) {
        nx_mgr_set_reason(svc, "containment cleanup failed; retaining supervision");
        return;
    }
    svc->has_proc = false;
    svc->group_kill_sent = false;
    svc->last_exit_code = svc->proc.signaled ? -1 : svc->proc.code;
    svc->last_signal = svc->proc.signaled ? svc->proc.signal : 0;
    if (svc->fail_after_stop) {
        /* A stop that already degraded (ExecStop spawn failure or an
         * unkillable group) owns the final outcome. The process may exit long
         * after the lifecycle was forced to FAILED; it must never fall through
         * to Restart= and silently override the explicit stop request. */
        svc->restart_pending = false;
        if (!nx_mgr_set_state(svc, NX_SERVICE_FAILED,
                              "required service failed after stop")) {
            nx_mgr_set_reason(svc, "required service failed after stop");
        }
        nx_mgr_propagate_failure(mgr, svc);
        return;
    }
    if (svc->unit.kind == NX_UNIT_KIND_SCRIPTED &&
        nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING) {
        if (!svc->proc.signaled && svc->proc.code == 0) {
            (void)nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "startup command completed");
        } else {
            (void)snprintf(why, sizeof(why), "startup command %s",
                           svc->proc.signaled ? "was killed" : "exited nonzero");
            if (!nx_mgr_set_state(svc, NX_SERVICE_FAILED, why)) {
                nx_mgr_set_reason(svc, why);
            }
            nx_mgr_propagate_failure(mgr, svc);
        }
        return;
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING) {
        if (svc->fail_after_stop) {
            (void)nx_mgr_set_state(svc, NX_SERVICE_FAILED, "required service failed");
            nx_mgr_propagate_failure(mgr, svc);
        } else if (quiescence == NX_PROC_GROUP_EMPTY_BEST_EFFORT) {
            (void)nx_mgr_set_state(svc, NX_SERVICE_STOPPED,
                                   "stopped (best-effort group quiescence; cooperative "
                                   "containment)");
        } else {
            (void)nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "stopped");
        }
        return;
    }
    if (svc->proc.signaled) {
        (void)snprintf(why, sizeof(why), "exited on signal %d", svc->proc.signal);
    } else {
        (void)snprintf(why, sizeof(why), "exited with code %d", svc->proc.code);
    }
    if (nx_mgr_restart_policy_matches(&svc->unit, svc->last_exit_code, svc->last_signal)) {
        schedule_restart(mgr, svc, why);
        return;
    }
    if (!svc->proc.signaled && svc->proc.code == 0) {
        if (quiescence == NX_PROC_GROUP_EMPTY_BEST_EFFORT) {
            (void)snprintf(why, sizeof(why),
                           "exited with code 0 (best-effort group quiescence; cooperative "
                           "containment)");
        }
        (void)nx_mgr_set_state(svc, NX_SERVICE_STOPPED, why);
        return;
    }
    if (!nx_mgr_set_state(svc, NX_SERVICE_FAILED, why)) {
        nx_mgr_set_reason(svc, why);
    }
    nx_mgr_propagate_failure(mgr, svc);
}

void nx_mgr_clear_activation(nx_service *svc)
{
    if (svc == NULL) {
        return;
    }
    nx_activation_packet_close(&svc->activation);
}

static bool required_restart_pending(nx_manager *mgr, const nx_service *svc,
                                     char *name, size_t cap)
{
    size_t i;
    for (i = 0; i < svc->unit.requires_count; i++) {
        const char *req = (const char *)svc->unit.requires + i * NX_UNIT_NAME_MAX;
        nx_service *dep = nx_mgr_find_service(mgr, req);
        if (dep != NULL && nx_lifecycle_state(&dep->life) == NX_SERVICE_FAILED &&
            dep->restart_pending) {
            (void)snprintf(name, cap, "%s", req);
            return true;
        }
    }
    return false;
}

static void restart_with_dependencies(nx_manager *mgr, nx_service *svc)
{
    nx_start_plan plan;
    nx_unit_diag diag;
    nx_error err;
    unsigned failed = 0;
    char waiting[NX_UNIT_NAME_MAX];

    if (required_restart_pending(mgr, svc, waiting, sizeof(waiting))) {
        svc->restart_pending = true;
        svc->restart_at_ms = nx_mgr_now_ms() + 500u;
        {
            char why[NX_LIFECYCLE_REASON_MAX];
            (void)snprintf(why, sizeof(why), "restart waiting for required service '%s'",
                           waiting);
            nx_mgr_set_reason(svc, why);
        }
        return;
    }
    err = nx_service_graph_plan(&mgr->graph, svc->unit.name, &plan, &diag);
    if (err != NX_OK) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s",
                       nx_unit_diag_message(&diag));
        svc->restart_pending = false;
        nx_mgr_set_reason(svc, "restart blocked: dependency plan failed");
        nx_mgr_propagate_failure(mgr, svc);
        return;
    }
    err = nx_mgr_stop_conflicts(mgr, &plan);
    if (err != NX_OK) {
        svc->restart_pending = false;
        nx_mgr_set_reason(svc, "restart blocked: conflicting unit did not stop");
        nx_mgr_propagate_failure(mgr, svc);
        return;
    }
    err = nx_mgr_run_plan(mgr, &plan, mgr->count, svc->unit.name, true, &failed);
    if (err != NX_OK && svc->restart_pending) {
        svc->restart_pending = false;
        nx_mgr_set_reason(svc, "restart blocked: dependency or start failure");
        nx_mgr_propagate_failure(mgr, svc);
    }
}

static unsigned poll_once(nx_manager *mgr)
{
    size_t i;
    unsigned changed = 0;
    uint64_t now = nx_mgr_now_ms();

    mgr->in_poll = true;
    /* stdout/stderr must be drained before lifecycle decisions so final
     * output is not lost when a process is reaped in this iteration. */
    nx_mgr_drain_outputs(mgr);
    changed += nx_mgr_poll_instances(mgr);
    for (i = 0; i < mgr->count; i++) {
        nx_service *svc = &mgr->services[i];
        if (svc->reload_active) {
            if (nx_mgr_reload_step(svc)) {
                changed++;
            }
        }
        if (svc->exec_stop_active) {
            if (nx_mgr_exec_stop_step(svc)) {
                changed++;
            }
            continue;
        }
        if (svc->has_proc) {
            bool leader_exited = svc->proc.exited;
            if (!leader_exited && svc->proc.active && nx_proc_poll(&svc->proc)) {
                leader_exited = true;
                changed++;
            }
            if (leader_exited) {
                if (nx_proc_group_alive(&svc->proc)) {
                    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING) {
                        /* A graceful stop owns the group until its deadline:
                         * the leader may exit first while descendants finish
                         * their own cleanup. Escalation is deadline-driven. */
                        nx_mgr_set_reason(svc,
                                          "leader exited; group finishing; waiting for stop deadline");
                    } else if (!svc->group_kill_sent) {
                        bool transitioned = false;
                        nx_error kill_err;
                        if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
                            transitioned = nx_mgr_set_state(svc, NX_SERVICE_FAILED,
                                                            "leader exited, group still alive");
                            if (!transitioned) {
                                nx_mgr_set_reason(svc, "leader exited, group still alive");
                            }
                        } else {
                            nx_mgr_set_reason(svc, "leader exited, group still alive");
                        }
                        kill_err = nx_mgr_kill_process_group(&svc->proc);
                        if (kill_err == NX_OK) {
                            svc->group_kill_sent = true;
                            svc->proc.group_kill_attempts = 0;
                            changed++;
                        } else if (svc->proc.identity_lost) {
                            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                                           "process-group identity lost for '%s'; "
                                           "group still alive", svc->unit.name);
                            nx_mgr_set_reason(svc, "leader reaped externally; group still "
                                                   "alive; identity lost; not signaling");
                            if (transitioned) {
                                changed++;
                            }
                        } else if (++svc->proc.group_kill_attempts >=
                                   NX_GROUP_KILL_MAX_ATTEMPTS) {
                            svc->group_kill_sent = true;
                            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                                           "SIGKILL failed for '%s' process group "
                                           "(%u attempts); awaiting quiescence",
                                           svc->unit.name, NX_GROUP_KILL_MAX_ATTEMPTS);
                            nx_mgr_set_reason(svc, "SIGKILL retry budget exhausted; "
                                                   "group still alive; awaiting quiescence");
                            if (transitioned) {
                                changed++;
                            }
                        } else {
                            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                                           "SIGKILL failed for '%s' process group "
                                           "(attempt %u/%u); will retry",
                                           svc->unit.name, svc->proc.group_kill_attempts,
                                           NX_GROUP_KILL_MAX_ATTEMPTS);
                            nx_mgr_set_reason(svc, "leader exited, group still alive; "
                                                   "SIGKILL failed; will retry");
                            if (transitioned) {
                                changed++;
                            }
                        }
                    }
                    if (nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPING) {
                        continue;
                    }
                } else {
                    nx_mgr_handle_exit(mgr, svc);
                    changed++;
                    continue;
                }
            }
        }
        if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING &&
            svc->unit.kind == NX_UNIT_KIND_SCRIPTED && svc->has_proc &&
            svc->start_deadline_ms != 0 && now >= svc->start_deadline_ms &&
            !svc->start_timeout_hit) {
            svc->start_timeout_hit = true;
            nx_mgr_set_reason(svc, "startup command timeout, killing");
            (void)nx_mgr_kill_process_group(&svc->proc);
            (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                           "startup command of '%s' timed out", svc->unit.name);
            changed++;
        }
        if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING && svc->has_proc && svc->proc.active &&
            now >= svc->stop_deadline_ms && !svc->stop_timeout_hit) {
            svc->stop_timeout_hit = true;
            nx_mgr_set_reason(svc, "stop timeout, escalating to group SIGKILL");
            changed++;
        }
        if (svc->has_proc && nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING &&
            now >= svc->stop_deadline_ms && !svc->group_kill_sent) {
            nx_error kill_err = nx_mgr_kill_process_group(&svc->proc);
            if (kill_err == NX_OK) {
                svc->group_kill_sent = true;
                svc->proc.group_kill_attempts = 0;
                svc->stop_timeout_hit = true;
                nx_mgr_set_reason(svc, "stop timeout, SIGKILL sent; awaiting quiescence");
                changed++;
            } else if (svc->proc.identity_lost ||
                       ++svc->proc.group_kill_attempts >= NX_GROUP_KILL_MAX_ATTEMPTS) {
                svc->group_kill_sent = true;
                (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                               "SIGKILL failed for '%s' process group after %u attempts; "
                               "group still alive", svc->unit.name,
                               NX_GROUP_KILL_MAX_ATTEMPTS);
                nx_mgr_set_reason(svc, "stop SIGKILL retry budget exhausted; retaining "
                                       "supervision");
                changed++;
            } else {
                nx_mgr_set_reason(svc, "stop SIGKILL failed; will retry");
            }
        }
        if (svc->stop_queued && nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
            svc->stop_queued = false;
            (void)nx_mgr_stop_with_release(mgr, svc->unit.name, true);
            changed++;
        }
        if (svc->start_queued && nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPED) {
            svc->start_queued = false;
            nx_lifecycle_set_target(&svc->life, NX_TARGET_STARTED);
            (void)nx_manager_start_from(mgr, svc->unit.name,
                                        (nx_activation_reason)svc->activation_sources);
            changed++;
        }
        if (svc->release_pending) {
            nx_service_state state = nx_lifecycle_state(&svc->life);

            if (nx_mgr_dependency_needed(mgr, svc)) {
                /* A new owner appeared; the dependency scheduler will decide
                 * when this unit actually becomes unused. */
                svc->release_pending = false;
            } else if (nx_mgr_job_covers(mgr, i)) {
                /* A queued stop already owns this unit and its closure; an
                 * independent release stop would duplicate the transition.
                 * This also covers the ordinary in-flight STOPPING case. */
            } else if (state == NX_SERVICE_STOPPED) {
                svc->release_pending = false;
                nx_mgr_release_unused_dependencies(mgr, svc->unit.name, NULL);
                changed++;
            } else if (now >= svc->release_retry_at_ms) {
                /* The release responsibility is manager-level and survives
                 * the instance lease array that created it. Retry here even
                 * when the node was only marked because an unrelated branch
                 * failed; an ownerless RUNNING branch must be reclaimed, and
                 * a STOPPING unit whose stop job failed must get a fresh job
                 * instead of waiting forever for a transition nobody owns. */
                nx_error err = nx_mgr_stop_with_release(mgr, svc->unit.name, true);
                if (err != NX_OK) {
                    svc->release_retry_at_ms = now + 500u;
                }
                changed++;
            }
        }
        if (svc->restart_pending && now >= svc->restart_at_ms) {
            restart_with_dependencies(mgr, svc);
            changed++;
        }
    }
    changed += nx_mgr_jobs_step(mgr);
    changed += nx_mgr_pending_starts_step(mgr);
    mgr->in_poll = false;
    return changed;
}

unsigned nx_manager_poll(nx_manager *mgr, unsigned timeout_ms)
{
    struct timespec ts;
    unsigned changed;

    if (mgr == NULL) {
        return 0;
    }
    /* Spawn-abort cleanup that could not be confirmed is retained here and
     * retried from the normal supervision loop. */
    {
        nx_error cleanup = nx_proc_pending_cleanup_step();
        if (cleanup != NX_OK || nx_proc_pending_cleanup_count() > 0) {
            (void)snprintf(mgr->cleanup_error, sizeof(mgr->cleanup_error),
                           "pending containment cleanup failed; retaining supervision");
        } else {
            mgr->cleanup_error[0] = '\0';
        }
    }
    changed = poll_once(mgr);
    if (changed == 0 && timeout_ms > 0) {
        ts.tv_sec = (time_t)(timeout_ms / 1000u);
        ts.tv_nsec = (long)(timeout_ms % 1000u) * 1000000L;
        (void)nanosleep(&ts, NULL);
    }
    return changed;
}

nx_error nx_manager_wait_state(nx_manager *mgr, const char *name, nx_service_state want,
                               unsigned timeout_ms)
{
    uint64_t deadline;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    deadline = nx_mgr_now_ms() + timeout_ms;
    for (;;) {
        const nx_service *svc = nx_manager_find_const(mgr, name);
        if (svc == NULL) {
            return NX_ERR_NOT_FOUND;
        }
        if (nx_lifecycle_state(&svc->life) == want) {
            return NX_OK;
        }
        if (nx_mgr_now_ms() >= deadline) {
            return NX_ERR_TIMEOUT;
        }
        (void)nx_manager_poll(mgr, 10);
    }
}

