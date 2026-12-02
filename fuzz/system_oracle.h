#ifndef NEXORA_FUZZ_SYSTEM_ORACLE_H
#define NEXORA_FUZZ_SYSTEM_ORACLE_H

#include "nexora/service/manager.h"

#include <dirent.h>
#include <stdbool.h>
#include <stddef.h>

/* Manager transitions can complete the job before the final state is
 * published. Poll a bounded number of times instead of asserting on the
 * immediate post-call state. */
static bool system_wait_state(nx_manager *mgr, const char *name,
                              nx_service_state wanted, unsigned tries)
{
    unsigned i;

    for (i = 0; i < tries; i++) {
        if (nx_manager_state(mgr, name) == wanted) {
            return true;
        }
        (void)nx_manager_poll(mgr, 1);
    }
    return nx_manager_state(mgr, name) == wanted;
}

/* Requires(dep) on owner: owner may only be RUNNING while dep is RUNNING.
 * A RUNNING dependency with a failed owner is legal; the reverse is not. */
static bool system_wait_requires(nx_manager *mgr, const char *dep,
                                 const char *owner, unsigned tries)
{
    unsigned i;

    for (i = 0; i < tries; i++) {
        if (nx_manager_state(mgr, owner) == NX_SERVICE_RUNNING &&
            nx_manager_state(mgr, dep) != NX_SERVICE_RUNNING) {
            return false;
        }
        (void)nx_manager_poll(mgr, 1);
    }
    return !(nx_manager_state(mgr, owner) == NX_SERVICE_RUNNING &&
             nx_manager_state(mgr, dep) != NX_SERVICE_RUNNING);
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
