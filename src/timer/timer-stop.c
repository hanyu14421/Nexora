#define _POSIX_C_SOURCE 200809L

#include "nexora/timer/timer.h"

#include <stdio.h>
#include <string.h>

static bool has_live_manager_identity(const nx_timers *timers)
{
    size_t i;

    for (i = 0; i < timers->unit_count; i++) {
        if (timers->runtimes[i].producer_registered ||
            timers->runtimes[i].occurrence_token_valid ||
            timers->runtimes[i].commit_token_valid) {
            return true;
        }
    }
    return false;
}

nx_error nx_timers_stop(nx_timers *timers)
{
    if (timers == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (has_live_manager_identity(timers)) {
        (void)snprintf(timers->last_error, sizeof(timers->last_error),
                       "timers own Manager producer generations; use stop_with_manager");
        return NX_ERR_CONFLICT;
    }
    memset(timers->runtimes, 0, sizeof(timers->runtimes));
    timers->started = false;
    return NX_OK;
}

nx_error nx_timers_stop_with_manager(nx_timers *timers, nx_manager *mgr)
{
    nx_timer_producer_ref refs[NX_TIMER_MAX];
    size_t count = 0;
    size_t i;
    nx_error err;

    if (timers == NULL || mgr == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < timers->unit_count; i++) {
        if (!timers->runtimes[i].producer_registered) {
            continue;
        }
        refs[count++] = timers->runtimes[i].producer;
    }
    if (count == 0) {
        /* No producer generation is live. A sealed/zero-token Manager must not
         * turn a vacuous Timer stop into a cleanup failure. */
        if (has_live_manager_identity(timers)) {
            (void)snprintf(timers->last_error, sizeof(timers->last_error),
                           "timers retain an occurrence token without a producer");
            return NX_ERR_CONFLICT;
        }
        memset(timers->runtimes, 0, sizeof(timers->runtimes));
        timers->started = false;
        return NX_OK;
    }
    err = nx_manager_timer_producers_close(mgr, refs, count);
    if (err != NX_OK) {
        (void)snprintf(timers->last_error, sizeof(timers->last_error),
                       "cannot close Timer producer generations: %s", nx_error_name(err));
        return err;
    }
    memset(timers->runtimes, 0, sizeof(timers->runtimes));
    timers->started = false;
    return NX_OK;
}
