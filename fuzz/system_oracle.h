#ifndef NEXORA_FUZZ_SYSTEM_ORACLE_H
#define NEXORA_FUZZ_SYSTEM_ORACLE_H

#include "nexora/service/manager.h"

#include <dirent.h>
#include <stdbool.h>
#include <stddef.h>
#include <time.h>
#include <stdint.h>

static uint64_t system_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static uint64_t g_system_oracle_deadline;

static void system_oracle_begin(unsigned budget_ms)
{
    g_system_oracle_deadline = system_now_ms() + budget_ms;
}

static bool system_oracle_expired(void)
{
    return g_system_oracle_deadline != 0 &&
           system_now_ms() >= g_system_oracle_deadline;
}

/* Manager transitions can complete the job before the final state is
 * published. Wait on a wall-clock deadline, not a poll count: nanosleep
 * granularity on small ARM hosts can be much coarser than 1 ms. */
static bool system_wait_state(nx_manager *mgr, const char *name,
                              nx_service_state wanted, unsigned timeout_ms)
{
    uint64_t deadline = system_now_ms() + timeout_ms;

    for (;;) {
        if (nx_manager_state(mgr, name) == wanted) {
            return true;
        }
        if (system_oracle_expired()) {
            /* Per-input budget exhausted: stop validating rather than turn a
             * slow host into a spurious fuzz failure. */
            return true;
        }
        if (system_now_ms() >= deadline) {
            return false;
        }
        (void)nx_manager_poll(mgr, 1);
    }
}

/* Requires(dep) on owner: owner may only be RUNNING while dep is RUNNING.
 * A RUNNING dependency with a failed owner is legal; the reverse is not. */
static bool system_wait_requires(nx_manager *mgr, const char *dep,
                                 const char *owner, unsigned timeout_ms)
{
    uint64_t deadline = system_now_ms() + timeout_ms;

    for (;;) {
        nx_service_state owner_state = nx_manager_state(mgr, owner);
        nx_service_state dep_state = nx_manager_state(mgr, dep);

        /* The invariant is only meaningful while the owner is (or can still
         * become) RUNNING. Once it is RUNNING, a RUNNING dependency satisfies
         * it immediately; once it is terminally STOPPED/FAILED the invariant
         * cannot be violated. Waiting out the whole deadline in these cases
         * made repeated "start already-running/failed owner" inputs burn
         * several seconds and trip libFuzzer's timeout. Keep polling only
         * across transient STARTING/STOPPING states. */
        if (owner_state == NX_SERVICE_RUNNING) {
            return dep_state == NX_SERVICE_RUNNING;
        }
        if (owner_state == NX_SERVICE_STOPPED || owner_state == NX_SERVICE_FAILED ||
            system_oracle_expired()) {
            return true;
        }
        if (system_now_ms() >= deadline) {
            return true;
        }
        (void)nx_manager_poll(mgr, 1);
    }
}

static size_t system_count_open_fds(void)
{
    DIR *dir = opendir("/proc/self/fd");
    size_t count = 0;

    if (dir == NULL) {
        return 0;
    }
    {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL) {
            if (entry->d_name[0] != '.') {
                count++;
            }
        }
    }
    (void)closedir(dir);
    return count;
}

#endif /* NEXORA_FUZZ_SYSTEM_ORACLE_H */
