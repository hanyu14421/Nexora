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
        svc->transition_seq++;
        {
            nx_service_transition *rec = &svc->transitions[svc->transition_next];
            rec->seq = svc->transition_seq;
            rec->at_ms = now;
            rec->from = from;
            rec->to = to;
            svc->transition_next =
                (svc->transition_next + 1u) % NX_SERVICE_TRANSITION_LOG;
        }
        if (to == NX_SERVICE_RUNNING) {
            svc->last_active_ms = now;
            svc->last_active_seq = svc->transition_seq;
            svc->has_run_since_inactive = true;
        } else if (to == NX_SERVICE_STOPPED || to == NX_SERVICE_FAILED) {
            svc->last_inactive_ms = now;
            svc->last_inactive_seq = svc->transition_seq;
            if (svc->has_run_since_inactive) {
                svc->last_run_exit_ms = now;
                svc->last_run_exit_seq = svc->transition_seq;
                svc->has_run_since_inactive = false;
            }
        }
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

bool nx_manager_service_observation(const nx_manager *mgr, const char *name,
                                    nx_service_observation *out)
{
    const nx_service *svc = nx_mgr_find_service((nx_manager *)mgr, name);

    if (svc == NULL || out == NULL) {
        return false;
    }
    out->state = nx_lifecycle_state(&svc->life);
    out->state_since_ms = svc->state_since_ms;
    out->transition_seq = svc->transition_seq;
    out->last_active_ms = svc->last_active_ms;
    out->last_inactive_ms = svc->last_inactive_ms;
    out->last_active_seq = svc->last_active_seq;
    out->last_inactive_seq = svc->last_inactive_seq;
    out->last_run_exit_ms = svc->last_run_exit_ms;
    out->last_run_exit_seq = svc->last_run_exit_seq;
    out->incarnation = mgr->incarnation;
    return true;
}

size_t nx_manager_transitions_since(const nx_manager *mgr, const char *name,
                                    uint64_t after_seq, nx_service_transition *out,
                                    size_t max, bool *lost)
{
    const nx_service *svc = nx_mgr_find_service((nx_manager *)mgr, name);
    size_t count;
    uint64_t oldest;
    size_t copied = 0;

    if (lost != NULL) {
        *lost = false;
    }
    if (svc == NULL || svc->transition_seq == 0 || out == NULL || max == 0) {
        return 0;
    }
    count = svc->transition_seq < NX_SERVICE_TRANSITION_LOG
                ? svc->transition_seq
                : NX_SERVICE_TRANSITION_LOG;
    oldest = svc->transition_seq - count + 1u;
    /* Avoid wrapping after_seq == UINT64_MAX. oldest is always >= 1 here. */
    if (after_seq < oldest - 1u && lost != NULL) {
        *lost = true;
    }
    for (uint64_t seq = oldest;; seq++) {
        size_t idx = (svc->transition_next + NX_SERVICE_TRANSITION_LOG -
                      count + (size_t)(seq - oldest)) %
                     NX_SERVICE_TRANSITION_LOG;
        if (svc->transitions[idx].seq != seq) {
            if (lost != NULL) {
                *lost = true;
            }
            continue;
        }
        if (seq <= after_seq) {
            continue;
        }
        if (copied < max) {
            out[copied++] = svc->transitions[idx];
        } else if (lost != NULL) {
            *lost = true;
        }
        if (seq == svc->transition_seq) {
            break;
        }
    }
    return copied;
}

