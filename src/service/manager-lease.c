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

    if (mgr == NULL || inst == NULL) {
        return;
    }
    for (i = 0; i < inst->lease_count; i++) {
        size_t index = inst->lease_deps[i];
        nx_service *dep;

        if (index >= mgr->count) {
            continue;
        }
        dep = &mgr->services[index];
        if (dep->transient_leases > 0) {
            dep->transient_leases--;
        }
        if (!nx_mgr_dependency_needed(mgr, dep)) {
            nx_error err = nx_mgr_stop_with_release(mgr, dep->unit.name, false);
            if (err != NX_OK) {
                (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                               "cannot release dependency '%s': stop failed",
                               dep->unit.name);
                dep->release_pending = true;
            }
        }
    }
    inst->lease_count = 0;
}
