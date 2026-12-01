#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>
#include <string.h>

/* A dependency may be stopped only when it was brought in implicitly and no
 * active unit still hard-requires it. Explicit activation is a lease owned by
 * the caller, never by a dependent. */
static bool still_needed(const nx_manager *mgr, const nx_service *dep)
{
    return nx_mgr_dependency_needed(mgr, dep);
}

static void release_from(nx_manager *mgr, const char *name, bool *visited,
                         bool allow_active_root)
{
    nx_service *svc;
    size_t deps[NX_UNIT_MAX];
    size_t dep_count;
    size_t i;
    bool local[NX_UNIT_MAX] = {false};

    if (mgr == NULL || name == NULL) {
        return;
    }
    if (visited == NULL) {
        visited = local;
    }
    svc = nx_mgr_find_service(mgr, name);
    if (svc == NULL) {
        return;
    }
    if (!allow_active_root && nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPED) {
        return;
    }
    {
        size_t idx = (size_t)(svc - mgr->services);
        if (idx >= NX_UNIT_MAX || visited[idx]) {
            return;
        }
        visited[idx] = true;
    }
    dep_count = nx_service_graph_requires(&mgr->graph, name, deps, NX_UNIT_MAX);
    for (i = 0; i < dep_count; i++) {
        nx_service *dep = &mgr->services[deps[i]];
        if (nx_lifecycle_state(&dep->life) == NX_SERVICE_STOPPED) {
            release_from(mgr, dep->unit.name, visited, false);
            continue;
        }
        if (still_needed(mgr, dep)) {
            continue;
        }
        {
            char msg[128];
            (void)snprintf(msg, sizeof(msg), "releasing dependency '%s'", dep->unit.name);
            nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, dep->unit.name, NX_OK, msg);
        }
        (void)nx_mgr_stop_with_release(mgr, dep->unit.name, false);
        if (nx_lifecycle_state(&dep->life) == NX_SERVICE_STOPPED) {
            /* The stop may have completed but reported an unrelated error
             * (for example output drain); a STOPPED node no longer owns its
             * lower dependencies, so release them regardless of that code. */
            release_from(mgr, dep->unit.name, visited, false);
        } else {
            /* Internal prepared nodes can reach STOPPED asynchronously after
             * the synchronous wait returns. Keep the manager-level release
             * obligation so poll_once() walks this node's lower dependencies
             * once it actually stops. */
            dep->release_pending = true;
            dep->release_retry_at_ms = 0;
        }
    }
    /* Wants edges are weak activation hints. They do not keep a unit alive
     * once the requesting unit is gone, but an active Requires holder still
     * wins through still_needed(). */
    dep_count = nx_service_graph_wants(&mgr->graph, name, deps, NX_UNIT_MAX);
    for (i = 0; i < dep_count; i++) {
        nx_service *dep = &mgr->services[deps[i]];
        if (nx_lifecycle_state(&dep->life) == NX_SERVICE_STOPPED) {
            release_from(mgr, dep->unit.name, visited, false);
            continue;
        }
        if (still_needed(mgr, dep)) {
            continue;
        }
        (void)nx_mgr_stop_with_release(mgr, dep->unit.name, false);
        if (nx_lifecycle_state(&dep->life) == NX_SERVICE_STOPPED) {
            /* See the Requires branch: a completed stop can still return a
             * non-fatal error after the state has already reached STOPPED. */
            release_from(mgr, dep->unit.name, visited, false);
        } else {
            dep->release_pending = true;
            dep->release_retry_at_ms = 0;
        }
    }
}

void nx_mgr_release_unused_dependencies(nx_manager *mgr, const char *name, bool *visited)
{
    release_from(mgr, name, visited, false);
}

/* A failed start leaves the target inactive (FAILED/STOPPED) but it may already
 * hold implicitly activated dependencies. Reclaim them by walking the same
 * closure from the failed target; the root is exempt from the "must be
 * STOPPED" check because it never reached RUNNING. */
void nx_mgr_release_after_failed_start(nx_manager *mgr, const char *name)
{
    release_from(mgr, name, NULL, true);
}
