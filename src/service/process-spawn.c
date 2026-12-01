#define _POSIX_C_SOURCE 200809L

#include "process_internal.h"

#include <ctype.h>
#include <errno.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NX_PROC_ENV_ITEM_MAX 256

nx_error nx_proc_spawn_plan(const char *command, nx_proc *proc, unsigned timeout_ms,
                            const nx_fd_plan *plan, int log_fd)
{
    return nx_proc_spawn_internal(command, proc, timeout_ms, plan, log_fd, log_fd, NULL, NULL);
}

nx_error nx_proc_spawn_plan_cgroup(const char *command, nx_proc *proc, unsigned timeout_ms,
                                   const nx_fd_plan *plan, int log_fd, const char *run_in_cgroup)
{
    return nx_proc_spawn_internal(command, proc, timeout_ms, plan, log_fd, log_fd, run_in_cgroup, NULL);
}

nx_error nx_proc_spawn_plan_options(const char *command, nx_proc *proc, unsigned timeout_ms,
                                    const nx_fd_plan *plan, int log_fd,
                                    const char *run_in_cgroup,
                                    const nx_proc_spawn_options *options)
{
    return nx_proc_spawn_internal(command, proc, timeout_ms, plan, log_fd, log_fd, run_in_cgroup,
                                  options);
}

nx_error nx_proc_spawn_plan_streams(const char *command, nx_proc *proc, unsigned timeout_ms,
                                    const nx_fd_plan *plan, int stdout_fd, int stderr_fd,
                                    const char *run_in_cgroup,
                                    const nx_proc_spawn_options *options)
{
    return nx_proc_spawn_internal(command, proc, timeout_ms, plan, stdout_fd, stderr_fd,
                                  run_in_cgroup, options);
}

nx_error nx_proc_spawn_with_options(const char *command, nx_proc *proc, unsigned timeout_ms,
                                    const nx_proc_spawn_options *options)
{
    nx_fd_plan empty;
    memset(&empty, 0, sizeof(empty));
    return nx_proc_spawn_internal(command, proc, timeout_ms, &empty, -1, -1, NULL, options);
}

nx_error nx_proc_spawn(const char *command, nx_proc *proc, unsigned timeout_ms)
{
    return nx_proc_spawn_with_options(command, proc, timeout_ms, NULL);
}

static bool valid_env_key(const char *key, size_t len)
{
    size_t i;

    if (len == 0 || !(isalpha((unsigned char)key[0]) || key[0] == '_')) {
        return false;
    }
    for (i = 1; i < len; i++) {
        if (!(isalnum((unsigned char)key[i]) || key[i] == '_')) {
            return false;
        }
    }
    return true;
}

nx_error nx_proc_apply_options(const nx_proc_spawn_options *options)
{
    size_t i;

    if (options == NULL) {
        return NX_OK;
    }
    if (options->environment_count > NX_PROC_ENV_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (options->working_directory != NULL && options->working_directory[0] != '\0') {
        if (options->working_directory[0] != '/' ||
            strlen(options->working_directory) >= NX_PROC_CWD_MAX) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (chdir(options->working_directory) != 0) {
            if (!(options->working_directory_optional && errno == ENOENT)) {
                return NX_ERR_IO;
            }
        }
    }
    if (options->has_umask) {
        if (options->umask > 0777u) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        (void)umask((mode_t)options->umask);
    }
    for (i = 0; i < options->environment_count; i++) {
        char item[NX_PROC_ENV_ITEM_MAX];
        char *eq;
        size_t len;

        if (options->environment[i] == NULL) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        len = strlen(options->environment[i]);
        if (len >= sizeof(item)) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        memcpy(item, options->environment[i], len + 1);
        eq = strchr(item, '=');
        if (eq == NULL || !valid_env_key(item, (size_t)(eq - item))) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        *eq = '\0';
        if (strcmp(item, "LISTEN_FDS") == 0 || strcmp(item, "LISTEN_FDNAMES") == 0 ||
            strcmp(item, "LISTEN_PID") == 0) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (setenv(item, eq + 1, 1) != 0) {
            return NX_ERR_IO;
        }
    }
    return NX_OK;
}
