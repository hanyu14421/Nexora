#define _POSIX_C_SOURCE 200809L

#include "nexora/config/unit.h"
#include "nexora/service/graph.h"
#include "nexora/service/manager.h"

#include <stdio.h>
#include <string.h>

#include "manager_internal.h"
#include "process_internal.h"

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
    /* Timer producer generations and accepted tokens are manager-lifetime
     * objects. Reinitializing while either is live would silently move old
     * tokens onto a fresh incarnation. */
    for (i = 0; i < NX_TIMER_PRODUCER_MAX; i++) {
        const nx_timer_producer_record *prod = &mgr->timer_producers[i];
        /* A closed generation is retired history, not a live producer. The
         * active request ledger below is still checked for pending/terminal
         * requests that cannot survive nx_manager_init(). */
        if (prod->active && !prod->closed) {
            return false;
        }
    }
    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        if (mgr->start_requests[i].active) {
            return false;
        }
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
