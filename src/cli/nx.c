/* nx: the single user-facing entry point.
 *
 * Subcommands fall into two groups:
 *   - built in: `help`, `verify` (read-only configuration checking);
 *   - delegated: the module front ends that already own their own command
 *     language (environment report, manager, socket activation, timer, log
 *     query, fdholder daemon, unified runtime). Delegation preserves their
 *     existing semantics and exit codes instead of duplicating argument
 *     parsing; the delegated binaries stay next to `nx` in the build tree.
 *
 * Long running daemons remain separate executables: they need their own
 * process identity and deployment, which is the documented exception in
 * issue #1 section 9.
 */
#define _POSIX_C_SOURCE 200809L

#include "nx-ctl.h"
#include "nexora/check/check.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "nexora/common/io.h"

typedef struct {
    const char *command;
    const char *binary;
    const char *summary;
} nx_subcommand;

static const nx_subcommand nx_commands[] = {
    {"env", "nx-envinfo", "print the detected Linux environment"},
    {"core", "nx-core-view", "print the core environment view and policy"},
    {"service", "nx-manager", "service operations: list, status, plan, start, stop, restart"},
    {"socket", "nx-activate", "socket activation runtime and listener status"},
    {"timer", "nx-timer", "timer units: triggers, state and polling"},
    {"log", "nx-log", "query and follow the JSON Lines log"},
    {"fdholder", "nx-fdholder", "s6 style fd holding daemon and client"},
    {"runtime", "nx-runtime", "unified runtime: manager + socket + timer + ipc"},
};

static void nx_overview(FILE *out)
{
    size_t i;

    (void)fprintf(out,
                  "nx - Nexora service manager entry point\n"
                  "\n"
                  "usage: nx COMMAND [ARGS...]\n"
                  "\n"
                  "commands:\n"
                  "  help              show this overview\n"
                  "  verify PATH...    read-only Unit configuration check (syntax + semantics)\n"
                  "          --fix      apply safe syntax repairs before checking\n"
                  "  ctl COMMAND       drive a running nx-runtime (ping/list/status/start/stop/...)\n");
    for (i = 0; i < sizeof(nx_commands) / sizeof(nx_commands[0]); i++) {
        (void)fprintf(out, "  %-16s  %s\n", nx_commands[i].command,
                      nx_commands[i].summary);
    }
    (void)fprintf(out,
                  "\nEach command accepts -h/--help. `nx verify` and `nx ctl` are built in;\n"
                  "the other commands delegate to their module front end, which keeps\n"
                  "its own arguments, output and exit codes. Long running daemons stay\n"
                  "separate binaries because they need their own process identity.\n"
                  "\nexit codes: 0 success, 1 operation failed, 2 usage error\n");
}

static bool nx_sibling_path(const char *name, char *out, size_t cap)
{
    char self[NX_PATH_MAX];
    char *slash;
    ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1u);

    if (n <= 0) {
        return false;
    }
    self[n] = '\0';
    slash = strrchr(self, '/');
    if (slash == NULL) {
        return false;
    }
    slash[1] = '\0';
    if (strlen(self) + strlen(name) + 1u > cap) {
        return false;
    }
    (void)snprintf(out, cap, "%s%s", self, name);
    return true;
}

static int nx_delegate(const nx_subcommand *command, int argc, char **argv)
{
    char path[NX_PATH_MAX];
    char *child_argv[32];
    int i;

    if (command->binary == NULL) {
        (void)fprintf(stderr, "nx: %s is built in and must not be delegated\n", command->command);
        return 127;
    }
    if (!nx_sibling_path(command->binary, path, sizeof(path)) || access(path, X_OK) != 0) {
        (void)fprintf(stderr, "nx: %s needs '%s' next to the nx binary\n", command->command,
                      command->binary);
        return 127;
    }
    if (argc > 30) {
        (void)fprintf(stderr, "nx: too many arguments\n");
        return 2;
    }
    child_argv[0] = (char *)command->binary;
    for (i = 1; i < argc; i++) {
        child_argv[i] = argv[i + 1]; /* drop the nx subcommand name */
    }
    child_argv[argc - 1] = NULL;
    (void)execv(path, child_argv);
    (void)fprintf(stderr, "nx: cannot execute '%s'\n", path);
    return 127;
}

int main(int argc, char **argv)
{
    size_t i;

    if (argc < 2) {
        nx_overview(stderr);
        return 2;
    }
    if (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0 ||
        strcmp(argv[1], "-h") == 0) {
        nx_overview(stdout);
        return 0;
    }
    if (strcmp(argv[1], "verify") == 0) {
        return nx_check_cli(argc - 1, argv + 1);
    }
    if (strcmp(argv[1], "ctl") == 0) {
        return nx_ctl_cli(argc - 1, argv + 1);
    }
    for (i = 0; i < sizeof(nx_commands) / sizeof(nx_commands[0]); i++) {
        if (strcmp(argv[1], nx_commands[i].command) == 0) {
            return nx_delegate(&nx_commands[i], argc, argv);
        }
    }
    (void)fprintf(stderr, "nx: unknown command '%s'\n\n", argv[1]);
    nx_overview(stderr);
    return 2;
}
