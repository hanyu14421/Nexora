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
