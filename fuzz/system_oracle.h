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
        if (nx_manager_state(mgr, owner) == NX_SERVICE_RUNNING &&
            nx_manager_state(mgr, dep) != NX_SERVICE_RUNNING) {
            return false;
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
