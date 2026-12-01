#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* A job is a queued transition, not a sleeping call. nx_mgr_jobs_step() is
 * invoked at the end of every poll after process exits have been reaped and
 * STOPPING deadlines have been handled. */
static nx_job *free_slot(nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < NX_JOB_MAX; i++) {
        if (!mgr->jobs[i].active) {
            return &mgr->jobs[i];
        }
    }
    return NULL;
}

void nx_mgr_jobs_init(nx_manager *mgr)
{
    memset(mgr->jobs, 0, sizeof(mgr->jobs));
    mgr->job_seq = 0;
    mgr->in_poll = false;
}

static void emit_start_result(nx_manager *mgr, const nx_job *job, nx_error err)
{
    if (job->target[0] == '\0') {
        return;
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, job->target, err,
                          err == NX_OK ? "started" : mgr->last_error);
}

static void fail_start_job(nx_manager *mgr, nx_job *job, const char *why)
{
    nx_service *target = nx_mgr_find_service(mgr, job->target);

    (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s", why);
    if (target != NULL) {
        target->explicit_active = false;
        target->release_pending = true;
        target->start_queued = false;
        nx_lifecycle_set_target(&target->life, NX_TARGET_STOPPED);
    }
    job->result = NX_ERR_IO;
    job->done = true;
    emit_start_result(mgr, job, NX_ERR_IO);
    if (target != NULL) {
        nx_mgr_release_after_failed_start(mgr, target->unit.name);
    }
}

static bool start_step(nx_manager *mgr, nx_job *job)
{
    for (;;) {
        bool pending = false;
        size_t i;

        if (job->deadline_ms != 0 && nx_mgr_now_ms() >= job->deadline_ms) {
            fail_start_job(mgr, job, "start job timed out");
            return true;
        }
        if (job->level >= job->plan.level_count) {
            nx_service *target = nx_mgr_find_service(mgr, job->target);
            if (job->require_target && target != NULL &&
                nx_lifecycle_state(&target->life) != NX_SERVICE_RUNNING) {
                fail_start_job(mgr, job, "target did not reach RUNNING");
                return true;
            }
            job->result = NX_OK;
            job->done = true;
            emit_start_result(mgr, job, NX_OK);
            return true;
        }
        for (i = 0; i < job->plan.count; i++) {
            nx_service *svc;
            nx_service_state state;
            char dep_name[NX_UNIT_NAME_MAX];

            if (job->plan.entries[i].level != job->level ||
                job->plan.entries[i].index >= mgr->count) {
                continue;
            }
            svc = &mgr->services[job->plan.entries[i].index];
            state = nx_lifecycle_state(&svc->life);
            if (state == NX_SERVICE_RUNNING) {
                continue;
            }
            if (state == NX_SERVICE_STARTING || state == NX_SERVICE_STOPPING) {
                pending = true;
                continue;
            }
            if (state == NX_SERVICE_FAILED && !svc->restart_pending) {
                char why[160];
                (void)snprintf(why, sizeof(why),
                               "unit '%s' failed before start plan completed", svc->unit.name);
                fail_start_job(mgr, job, why);
                return true;
            }
            if (nx_mgr_required_dep_unavailable(mgr, &svc->unit, dep_name, sizeof(dep_name))) {
                char why[160];
                (void)snprintf(why, sizeof(why), "required unit '%s' is not running", dep_name);
                if (nx_mgr_set_state(svc, NX_SERVICE_FAILED, why)) {
                    nx_mgr_propagate_failure(mgr, svc);
                } else {
                    nx_mgr_set_reason(svc, why);
                }
                fail_start_job(mgr, job, why);
                return true;
            }
            if (nx_mgr_start_unit(mgr, svc) != NX_OK) {
                fail_start_job(mgr, job, mgr->last_error);
                return true;
            }
            if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING) {
                pending = true;
            }
        }
        if (pending) {
            return false;
        }
        job->level++;
    }
}

static void emit_stop_result(nx_manager *mgr, const nx_job *job, nx_error err)
{
    if (job->target[0] == '\0') {
        return;
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, job->target, err,
                          err == NX_OK ? "stopped" : mgr->last_error);
}

static void fail_stop_job(nx_manager *mgr, nx_job *job, const char *why)
{
    nx_service *target = nx_mgr_find_service(mgr, job->target);
    const char *final_why = why;

    if (target != NULL && target->proc.identity_lost &&
        strstr(why, "identity lost") == NULL) {
        final_why = "process-group identity lost; cannot stop safely";
    }
    (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "%s", final_why);
    if (target != NULL) {
        /* A failed step does not cancel the release obligation. If the failure
         * is on the job's own target, leave it in STOPPING with a retry mark so
         * the manager-level release path can enqueue a fresh stop once the
         * blocking resource (for example ExecReload reap) clears. If a
         * dependent failed before the target, retry that dependent first;
         * stopping the target while its dependent still owns resources would
         * violate the safety rule that made the stop fail. */
        nx_service *failed = NULL;
        if (job->stop_pos < job->stop_count) {
            failed = &mgr->services[job->stop_order[job->stop_pos]];
        }
        if (failed != NULL) {
            failed->release_pending = true;
            failed->release_retry_at_ms = nx_mgr_now_ms() + 500u;
        }
        /* Any failed stop keeps a manager-level retry obligation on the
         * target. A dependent may clear first; once it does, the target still
         * has to be stopped, even when the failed job was not a release stop. */
        target->release_pending = true;
        if (failed == target) {
            target->release_retry_at_ms = nx_mgr_now_ms() + 500u;
        }
    }
    job->result = NX_ERR_IO;
    job->done = true;
    emit_stop_result(mgr, job, NX_ERR_IO);
}

static bool stop_step(nx_manager *mgr, nx_job *job)
{
    while (job->stop_pos < job->stop_count) {
        nx_service *svc = &mgr->services[job->stop_order[job->stop_pos]];
        bool done = false;
        nx_error err = nx_mgr_stop_step(mgr, svc, &done);

        if (err != NX_OK) {
            char why[192];
            if (strcmp(svc->unit.name, job->target) != 0) {
                (void)snprintf(why, sizeof(why),
                               "dependent '%s' did not release its resources; refusing to stop "
                               "'%s'", svc->unit.name, job->target);
            } else if (svc->proc.identity_lost) {
                (void)snprintf(why, sizeof(why),
                               "process-group identity lost for '%s'; cannot stop safely",
                               svc->unit.name);
            } else {
                (void)snprintf(why, sizeof(why), "stop of '%s' did not complete",
                               svc->unit.name);
            }
            fail_stop_job(mgr, job, why);
            return true;
        }
        if (!done) {
            return false;
        }
        job->stop_pos++;
    }
    {
        nx_service *target = nx_mgr_find_service(mgr, job->target);
        nx_service_state state = target != NULL ? nx_lifecycle_state(&target->life)
                                                : NX_SERVICE_STOPPED;

        if (target != NULL && state != NX_SERVICE_STOPPED && state != NX_SERVICE_FAILED) {
            fail_stop_job(mgr, job, "target did not reach STOPPED");
            return true;
        }
        if (job->release && target != NULL && state == NX_SERVICE_STOPPED) {
            target->release_pending = false;
            nx_mgr_release_unused_dependencies(mgr, target->unit.name, NULL);
        }
    }
    job->result = NX_OK;
    job->done = true;
    emit_stop_result(mgr, job, NX_OK);
    return true;
}

unsigned nx_mgr_jobs_step(nx_manager *mgr)
{
    unsigned changed = 0;
    size_t i;

    for (i = 0; i < NX_JOB_MAX; i++) {
        nx_job *job = &mgr->jobs[i];

        if (!job->active || job->done) {
            continue;
        }
        if (job->kind == NX_JOB_START && start_step(mgr, job)) {
            changed++;
        } else if (job->kind == NX_JOB_STOP && stop_step(mgr, job)) {
            changed++;
        }
        if (job->done) {
            nx_mgr_tokens_job_terminal(mgr, job->id, job->result);
            job->active = false;
        }
    }
    return changed;
}

bool nx_mgr_job_covers(const nx_manager *mgr, size_t service_index)
{
    size_t i;
    size_t j;

    if (mgr == NULL) {
        return false;
    }
    for (i = 0; i < NX_JOB_MAX; i++) {
        const nx_job *job = &mgr->jobs[i];
        if (!job->active || job->done) {
            continue;
        }
        if (job->kind == NX_JOB_START) {
            for (j = 0; j < job->plan.count; j++) {
                if (job->plan.entries[j].index == service_index) {
                    return true;
                }
            }
        } else {
            for (j = 0; j < job->stop_count; j++) {
                if (job->stop_order[j] == service_index) {
                    return true;
                }
            }
        }
    }
    return false;
}

size_t nx_manager_job_count(const nx_manager *mgr)
{
    return nx_mgr_jobs_active(mgr);
}

bool nx_manager_service_busy(const nx_manager *mgr, const char *name)
{
    const nx_service *svc;

    if (mgr == NULL || name == NULL) {
        return false;
    }
    svc = nx_mgr_find_service((nx_manager *)mgr, name);
    if (svc == NULL || svc < mgr->services || (size_t)(svc - mgr->services) >= mgr->count) {
        return false;
    }
    return svc->conflict_start_pending || svc->start_queued ||
           nx_mgr_job_covers(mgr, (size_t)(svc - mgr->services));
}

static uint64_t active_job_budget_ms(const nx_manager *mgr)
{
    uint64_t budget = 0;
    size_t i;

    for (i = 0; i < NX_JOB_MAX; i++) {
        const nx_job *job = &mgr->jobs[i];

        if (!job->active || job->done) {
            continue;
        }
        budget += 5000u;
        if (job->kind == NX_JOB_START) {
            size_t j;
            for (j = 0; j < job->plan.count; j++) {
                size_t idx = job->plan.entries[j].index;
                if (idx < mgr->count) {
                    budget += (uint64_t)mgr->services[idx].unit.timeout_start_sec * 1000u;
                }
            }
        } else {
            size_t j;
            for (j = 0; j < job->stop_count; j++) {
                size_t idx = job->stop_order[j];
                if (idx < mgr->count) {
                    budget += (uint64_t)mgr->services[idx].unit.timeout_stop_sec * 1000u;
                }
            }
        }
    }
    return budget;
}

uint64_t nx_manager_job_wait_ms(const nx_manager *mgr)
{
    if (mgr == NULL) {
        return 0;
    }
    return active_job_budget_ms(mgr);
}

size_t nx_mgr_jobs_active(const nx_manager *mgr)
{
    size_t i;
    size_t n = 0;

    if (mgr == NULL) {
        return 0;
    }
    for (i = 0; i < NX_JOB_MAX; i++) {
        if (mgr->jobs[i].active) {
            n++;
        }
    }
    return n;
}

bool nx_mgr_start_job_covers(const nx_manager *mgr, size_t service_index)
{
    size_t i;
    size_t j;

    for (i = 0; i < NX_JOB_MAX; i++) {
        const nx_job *job = &mgr->jobs[i];
        if (!job->active || job->done || job->kind != NX_JOB_START) {
            continue;
        }
        for (j = 0; j < job->plan.count; j++) {
            if (job->plan.entries[j].index == service_index) {
                return true;
            }
        }
    }
    return false;
}

static bool active_start_covers(const nx_manager *mgr, size_t service_index)
{
    return nx_mgr_start_job_covers(mgr, service_index);
}

nx_error nx_mgr_enqueue_start_plan(nx_manager *mgr, const nx_start_plan *plan,
                                   const char *target, bool require_target,
                                   uint64_t *job_id_out)
{
    nx_job *job;
    nx_service *requested = target != NULL ? nx_mgr_find_service(mgr, target) : NULL;

    if (job_id_out != NULL) {
        *job_id_out = 0;
    }
    /* A start request for a unit already covered by an in-flight start job is
     * merged, not queued twice. This mirrors the target-state model: the
     * second request only adds an activation source / explicit owner. */
    if (requested != NULL) {
        size_t idx = (size_t)(requested - mgr->services);
        if (idx < mgr->count && active_start_covers(mgr, idx)) {
            return NX_OK;
        }
    }
    job = free_slot(mgr);
    if (job == NULL) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "job queue is full; start request rejected");
        return NX_ERR_CONFLICT;
    }
    if (plan->count == 0) {
        return NX_OK;
    }
    {
        size_t a;
        size_t b;
        for (a = 0; a < plan->count; a++) {
            if (plan->entries[a].index >= mgr->count) {
                continue;
            }
            for (b = a + 1; b < plan->count; b++) {
                if (plan->entries[b].index >= mgr->count) {
                    continue;
                }
                if (nx_mgr_unit_conflicts(
                        &mgr->services[plan->entries[a].index].unit,
                        &mgr->services[plan->entries[b].index].unit)) {
                    (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                                   "start plan contains conflicting units '%s' and '%s'",
                                   mgr->services[plan->entries[a].index].unit.name,
                                   mgr->services[plan->entries[b].index].unit.name);
                    return NX_ERR_CONFLICT;
                }
            }
        }
    }
    memset(job, 0, sizeof(*job));
    job->id = ++mgr->job_seq;
    job->kind = NX_JOB_START;
    job->active = true;
    job->plan = *plan;
    job->require_target = require_target;
    /* No whole-job deadline: each unit's own TimeoutStartSec/StopTimeout
     * bounds its step, and a job may legitimately take longer than a fixed
     * 5-minute wall clock when configured timeouts are larger. */
    job->deadline_ms = 0;
    if (job_id_out != NULL) {
        *job_id_out = job->id;
    }
    if (target != NULL) {
        (void)snprintf(job->target, sizeof(job->target), "%s", target);
    }
    if (requested != NULL) {
        requested->explicit_active = true;
        requested->release_pending = false;
    }
    return NX_OK;
}

static void collect_stop(nx_manager *mgr, const char *name, bool *visited, nx_job *job,
                         const char *root, bool release)
{
    nx_service *svc = nx_mgr_find_service(mgr, name);
    size_t idx;
    size_t i;

    if (svc == NULL) {
        return;
    }
    idx = (size_t)(svc - mgr->services);
    if (idx >= NX_UNIT_MAX || visited[idx]) {
        return;
    }
    visited[idx] = true;
    for (i = 0; i < mgr->count; i++) {
        nx_service *dep = &mgr->services[i];
        if (nx_lifecycle_state(&dep->life) == NX_SERVICE_STOPPED) {
            continue;
        }
        if (!nx_mgr_list_contains((const char *)dep->unit.requires,
                                  dep->unit.requires_count, name)) {
            continue;
        }
        dep->explicit_active = false;
        /* A restart stops this subtree only to start it again. Setting
         * release_pending here would let the release scheduler stop the
         * dependencies the restarted unit still requires. */
        if (release) {
            dep->release_pending = true;
        }
        collect_stop(mgr, dep->unit.name, visited, job, root, release);
    }
    if (job->stop_count < NX_UNIT_MAX) {
        if (strcmp(name, root) != 0) {
            nx_service *dep = nx_mgr_find_service(mgr, name);
            if (dep != NULL) {
                dep->explicit_active = false;
                if (release) {
                    dep->release_pending = true;
                }
            }
        }
        job->stop_order[job->stop_count++] = idx;
    }
}

nx_error nx_mgr_enqueue_stop(nx_manager *mgr, const char *name, bool release)
{
    nx_job *job;
    nx_service *svc;
    size_t i;
    bool visited[NX_UNIT_MAX] = {false};

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    svc = nx_mgr_find_service(mgr, name);
    if (svc == NULL) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "unknown unit '%s'", name);
        return NX_ERR_NOT_FOUND;
    }
    for (i = 0; i < NX_JOB_MAX; i++) {
        nx_job *old = &mgr->jobs[i];
        if (old->active && !old->done && old->kind == NX_JOB_STOP &&
            strcmp(old->target, name) == 0) {
            /* A later stop that asks for dependency release upgrades the
             * existing job; dropping the obligation would leave the target
             * stopped but its unused dependencies owned forever. */
            if (release) {
                old->release = true;
            }
            return NX_OK;
        }
    }
    job = free_slot(mgr);
    if (job == NULL) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "job queue is full; stop request rejected");
        return NX_ERR_CONFLICT;
    }
    memset(job, 0, sizeof(*job));
    job->id = ++mgr->job_seq;
    job->kind = NX_JOB_STOP;
    job->active = true;
    job->release = release;
    (void)snprintf(job->target, sizeof(job->target), "%s", name);
    job->deadline_ms = 0;
    collect_stop(mgr, name, visited, job, name, release);
    return NX_OK;
}

nx_error nx_mgr_wait_jobs(nx_manager *mgr, unsigned timeout_ms)
{
    uint64_t deadline;
    uint64_t budget;

    if (mgr == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr->in_poll) {
        return NX_OK;
    }
    budget = timeout_ms == 0 ? active_job_budget_ms(mgr) : (uint64_t)timeout_ms;
    if (budget == 0) {
        return NX_OK;
    }
    deadline = nx_mgr_now_ms() + budget;
    while (nx_mgr_jobs_active(mgr) > 0) {
        if (nx_mgr_now_ms() >= deadline) {
            return NX_ERR_TIMEOUT;
        }
        (void)nx_manager_poll(mgr, 2);
    }
    return NX_OK;
}
