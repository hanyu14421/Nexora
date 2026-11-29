#define _POSIX_C_SOURCE 200809L

#include "nexora/service/manager.h"

#include <stdint.h>
#include <time.h>

#include "manager_internal.h"

uint64_t nx_mgr_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

void nx_mgr_set_reason(nx_service *svc, const char *reason)
{
    if (reason == NULL) {
        return;
    }
    nx_lifecycle_note(&svc->life, reason);
}

bool nx_mgr_set_state(nx_service *svc, nx_service_state to, const char *reason)
{
    nx_service_state from;
    uint64_t now;
    bool changed;

    if (svc == NULL) {
        return false;
    }
    from = nx_lifecycle_state(&svc->life);
    now = nx_mgr_now_ms();
    changed = nx_lifecycle_transition(&svc->life, to, now, reason);
    if (changed) {
        svc->state_since_ms = now;
        if (to == NX_SERVICE_RUNNING && !svc->stop_queued) {
            nx_lifecycle_set_target(&svc->life, NX_TARGET_STARTED);
        } else if (to == NX_SERVICE_STOPPED && !svc->start_queued) {
            nx_lifecycle_set_target(&svc->life, NX_TARGET_STOPPED);
            svc->activation_sources = 0;
        } else if (to == NX_SERVICE_FAILED && !svc->restart_pending) {
            nx_lifecycle_set_target(&svc->life, NX_TARGET_STOPPED);
        }
        nx_mgr_emit_state_event(svc, from, to, reason);
    }
    return changed;
}

const char *nx_manager_error_message(const nx_manager *mgr)
{
    if (mgr == NULL) {
        return "";
    }
    if (mgr->last_error[0] != '\0') {
        return mgr->last_error;
    }
    return mgr->cleanup_error;
}

const char *nx_manager_cleanup_error_message(const nx_manager *mgr)
{
    return mgr == NULL ? "" : mgr->cleanup_error;
}

uint64_t nx_manager_state_since_ms(const nx_manager *mgr, const char *name)
{
    const nx_service *svc = nx_mgr_find_service((nx_manager *)mgr, name);
    return svc == NULL ? 0 : svc->state_since_ms;
}

