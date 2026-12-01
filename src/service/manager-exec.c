#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <string.h>

static const char default_path[] = "PATH=" NX_DEFAULT_PATH;

void nx_mgr_exec_options(const nx_unit *unit, nx_proc_spawn_options *options)
{
    size_t i;
    bool has_path = false;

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
        if (strncmp(unit->environment[i], "PATH=", 5) == 0) {
            has_path = true;
        }
    }
    /* Services must not inherit the manager's possibly sbin-less PATH. An
     * explicit Environment=PATH= always wins. */
    if (!has_path && options->environment_count < NX_PROC_ENV_MAX) {
        options->environment[options->environment_count++] = default_path;
    }
    if (unit->has_working_directory) {
        options->working_directory = unit->working_directory;
        options->working_directory_optional = unit->working_directory_optional;
    }
    options->has_umask = unit->has_umask;
    options->umask = unit->umask;
}
