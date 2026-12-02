#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

/* Synchronous API waits are scoped deliberately:
 * - nx_mgr_wait_jobs() waits for every active job (start-all and plan-wide
 *   callers need the whole transition).
 * - nx_mgr_wait_service_jobs() waits only for the named unit's own job, so an
 *   unrelated slow start/stop cannot turn a completed synchronous operation
 *   into a timeout. The status is still verified by the caller afterwards. */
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
    budget = timeout_ms == 0 ? nx_mgr_active_job_budget_ms(mgr) : (uint64_t)timeout_ms;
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

static bool job_after_baseline(const nx_manager *mgr, uint64_t baseline)
{
    size_t i;

    for (i = 0; i < NX_JOB_MAX; i++) {
        const nx_job *job = &mgr->jobs[i];
        if (job->active && !job->done && job->id > baseline) {
            return true;
        }
    }
    return false;
}

nx_error nx_mgr_wait_service_jobs(nx_manager *mgr, const char *name, unsigned timeout_ms,
                                  uint64_t baseline_job_id)
{
    nx_service *svc;
    size_t index;
    uint64_t deadline;
    uint64_t budget;

    if (mgr == NULL || name == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr->in_poll) {
        return NX_OK;
    }
    svc = nx_mgr_find_service(mgr, name);
    if (svc == NULL || svc < mgr->services ||
        (size_t)(svc - mgr->services) >= mgr->count) {
        return NX_OK;
    }
    index = (size_t)(svc - mgr->services);
    budget = timeout_ms == 0 ? nx_mgr_service_job_budget_ms(mgr, index) : (uint64_t)timeout_ms;
    if (budget == 0 && !nx_manager_service_busy(mgr, name) &&
        !svc->start_queued && !svc->stop_queued && !job_after_baseline(mgr, baseline_job_id)) {
        return NX_OK;
    }
    deadline = nx_mgr_now_ms() + budget;
    while (nx_manager_service_busy(mgr, name) || svc->start_queued || svc->stop_queued ||
           job_after_baseline(mgr, baseline_job_id)) {
        if (nx_mgr_now_ms() >= deadline) {
            return NX_ERR_TIMEOUT;
        }
        (void)nx_manager_poll(mgr, 2);
        svc = nx_mgr_find_service(mgr, name);
        if (svc == NULL) {
            return NX_OK;
        }
    }
    return NX_OK;
}
