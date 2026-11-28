#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <string.h>

void nx_mgr_exec_options(const nx_unit *unit, nx_proc_spawn_options *options)
{
    size_t i;

    if (options == NULL) {
        return;
    }
    memset(options, 0, sizeof(*options));
    if (unit == NULL) {
        return;
    }
    options->environment_count = unit->environment_count;
    for (i = 0; i < unit->environment_count && i < NX_PROC_ENV_MAX; i++) {
        options->environment[i] = unit->environment[i];
    }
    if (unit->has_working_directory) {
        options->working_directory = unit->working_directory;
    }
    options->has_umask = unit->has_umask;
    options->umask = unit->umask;
}
