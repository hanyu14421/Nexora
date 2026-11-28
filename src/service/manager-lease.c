#define _POSIX_C_SOURCE 200809L

/* Dependency leases for transient Accept=yes instances. A lease is an
 * explicit reference, not a rescan of Requires= strings: two instances share
 * the same helper through a counter, and release stops the helper only when
 * the last owner is gone. */
#include "manager_internal.h"

#include <stdio.h>
#include <string.h>

bool nx_mgr_dependency_needed(const nx_manager *mgr, const nx_service *dep)
{
    if (mgr == NULL || dep == NULL) {
        return false;
    }
    if (dep->explicit_active || dep->transient_leases > 0) {
        return true;
    }
    return nx_manager_active_requires(mgr, dep->unit.name) > 0;
}

static bool lease_contains(const nx_instance *inst, size_t index)
{
    size_t i;

    for (i = 0; i < inst->lease_count; i++) {
        if (inst->lease_deps[i] == index) {
            return true;
        }
    }
    return false;
}

void nx_mgr_acquire_instance_leases(nx_manager *mgr, nx_instance *inst,
                                    const nx_start_plan *plan, size_t service_count)
{
    size_t i;

    if (mgr == NULL || inst == NULL || plan == NULL || inst->lease_count > 0) {
        return; /* a restarted handler keeps the leases it already owns */
    }
    for (i = 0; i < plan->count; i++) {
        size_t index = plan->entries[i].index;
        if (index >= service_count || index >= mgr->count ||
            lease_contains(inst, index)) {
            continue;
        }
        if (inst->lease_count >= NX_UNIT_MAX) {
            break;
        }
        inst->lease_deps[inst->lease_count++] = index;
        mgr->services[index].transient_leases++;
    }
}

void nx_mgr_release_instance_leases(nx_manager *mgr, nx_instance *inst)
{
    size_t i;
    nx_error first_err = NX_OK;

    if (mgr == NULL || inst == NULL || inst->lease_count == 0) {
        return;
    }
    /* Drop every lease first, then stop in reverse topological order. The
     * acquisition order is dependency-first (B, A for handler -> A -> B);
     * releasing A first lets its own stop path recursively release B. Stopping
     * in acquisition order left B running after A had already stopped because
     * the release below A was not revisited. */
    for (i = 0; i < inst->lease_count; i++) {
        size_t index = inst->lease_deps[i];
        if (index < mgr->count && mgr->services[index].transient_leases > 0) {
            mgr->services[index].transient_leases--;
        }
    }
    /* The instance is going away, so every dependency it leased now has a
     * manager-level release obligation. Mark them all before stopping the
     * first branch: if that branch cannot finish (or is merely still in
     * flight after a nested wait), the reverse walk below stops early, and
     * unmarked lower branches would otherwise stay RUNNING forever. A
     * successful stop clears its own mark; one that found a new owner is
     * cleared by poll_once(). */
    for (i = 0; i < inst->lease_count; i++) {
        size_t index = inst->lease_deps[i];
        if (index < mgr->count) {
            mgr->services[index].release_pending = true;
        }
    }
    for (i = inst->lease_count; i > 0; i--) {
        size_t index = inst->lease_deps[i - 1];
        nx_service *dep;
        nx_error err;

        if (index >= mgr->count) {
            continue;
        }
        dep = &mgr->services[index];
        if (nx_mgr_dependency_needed(mgr, dep)) {
            continue;
        }
        /* release=true makes the stop recurse into this unit's own Requires
         * closure. If the stop fails, keep the release obligation and stop
         * walking: a lower dependency must not be stopped while its requiring
         * unit still owns a process or cleanup resource. */
        err = nx_mgr_stop_with_release(mgr, dep->unit.name, true);
        if (err == NX_OK && nx_lifecycle_state(&dep->life) != NX_SERVICE_STOPPED &&
            mgr->in_poll) {
            /* Instance teardown is the one release path whose completion the
             * caller observes synchronously (lease_count and instance count
             * drop before return). Drive the queued job here without blocking
             * the public manager API's own job-driven poll entirely. */
            bool saved = mgr->in_poll;
            mgr->in_poll = false;
            (void)nx_mgr_wait_jobs(mgr, 120000u);
            mgr->in_poll = saved;
        }
        if (err == NX_OK && nx_lifecycle_state(&dep->life) != NX_SERVICE_STOPPED) {
            dep->release_pending = true;
            break;
        }
        if (err != NX_OK) {
            if (first_err == NX_OK) {
                first_err = err;
                (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                               "cannot release dependency '%s': stop failed",
                               dep->unit.name);
            }
            dep->release_pending = true;
            for (size_t j = i; j > 0; j--) {
                size_t lower = inst->lease_deps[j - 1];
                if (lower < mgr->count) {
                    mgr->services[lower].release_pending = true;
                }
            }
            break;
        }
    }
    inst->lease_count = 0;
}
