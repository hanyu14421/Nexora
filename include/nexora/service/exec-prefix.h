/* Exec command-line prefixes shared by service and socket hooks.
 *
 * Nexora keeps the existing shell execution model for ordinary commands and
 * only switches to direct exec for the '@' prefix, where an executable and a
 * custom argv[0] are required. */
#ifndef NEXORA_SERVICE_EXEC_PREFIX_H
#define NEXORA_SERVICE_EXEC_PREFIX_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_EXEC_ARGV_MAX 128
#define NX_EXEC_PATH_MAX 512
#define NX_EXEC_TEXT_MAX 1100

typedef struct {
    bool no_env_substitution; /* ':' */
    bool full_privileges;     /* '+' */
    bool credentials_only;    /* '!' or '!!' */
    bool has_custom_argv0;    /* '@' */
    /* '@': direct executable + argv vector. argv[0] is the configured
     * custom argv[0], not the executable path. */
    char executable[NX_EXEC_PATH_MAX];
    char *argv[NX_EXEC_ARGV_MAX + 1];
    unsigned argc;
    /* Non-'@': command passed to /bin/sh -c after prefix removal (and $
     * escaping for ':'). Points into the original command or text[]. */
    const char *shell_command;
    char text[NX_EXEC_TEXT_MAX];
} nx_exec_command;

/* Parse leading Exec prefixes and validate '@' command lines. Ordinary
 * commands keep their existing shell semantics. Returns NX_ERR_PARSE for an
 * invalid prefix combination or malformed '@' vector. */
nx_error nx_exec_command_parse(const char *command, nx_exec_command *out);

/* Child-side execution after fds, cgroup, environment and cwd are applied.
 * Returns an errno value on failure. */
int nx_exec_child_exec(const nx_exec_command *command);

#ifdef __cplusplus
}
#endif
#endif
