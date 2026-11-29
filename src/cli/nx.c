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

#include "frontends.h"
#include "nx-ctl.h"
#include "shutdown-alias.h"
#include "log-cli.h"
#include "nexora/check/check.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "nexora/common/io.h"

typedef struct {
    const char *command;
    const char *binary;              /* delegated executable, or NULL */
    int (*run)(int argc, char **argv); /* built-in implementation, or NULL */
    const char *summary;
} nx_subcommand;

static const nx_subcommand nx_commands[] = {
    {"env", NULL, nx_env_cli, "print the detected Linux environment"},
    {"core", NULL, nx_core_view_cli, "print the core environment view and policy"},
    {"service", NULL, nx_service_cli,
     "service operations: list, status, plan, start, stop, restart"},
    {"socket", NULL, nx_activation_cli, "socket activation runtime and listener status"},
    {"timer", NULL, nx_timer_cli, "timer units: triggers, state and polling"},
    {"log", NULL, nx_log_cli, "query and follow the JSON Lines log"},
    {"fdholder", NULL, nx_fdholder_cli, "s6 style fd holding daemon and client"},
    {"runtime", "nx-runtime", NULL, "unified runtime: manager + socket + timer + ipc"},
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
                  "  ctl COMMAND       drive a running nx-runtime (ping/list/status/start/stop/...)\n"
                  "  logs [OPTIONS]    query the runtime log with nx-log-compatible filters\n");
    for (i = 0; i < sizeof(nx_commands) / sizeof(nx_commands[0]); i++) {
        (void)fprintf(out, "  %-16s  %s\n", nx_commands[i].command,
                      nx_commands[i].summary);
    }
    (void)fprintf(out,
                  "\nEach command accepts -h/--help. All query and control front ends are\n"
                  "built into nx; only the runtime daemon stays a separate executable.\n"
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
    {
        size_t self_len = strlen(self);
        size_t name_len = strlen(name);

        if (self_len + name_len + 1u > cap) {
            return false;
        }
        memcpy(out, self, self_len);
        memcpy(out + self_len, name, name_len + 1u);
    }
    return true;
}

static bool nx_join_path(char *out, size_t cap, const char *base, const char *suffix)
{
    size_t base_len = strlen(base);
    size_t suffix_len = strlen(suffix);

    if (base_len + suffix_len >= cap) {
        return false;
    }
    memcpy(out, base, base_len);
    memcpy(out + base_len, suffix, suffix_len + 1u);
    return true;
}

/* `nx logs` is a thin convenience wrapper: nx_log_cli owns the query language,
 * while this command only supplies the runtime's default log path. Keeping
 * the parser in one place avoids a second, subtly different query syntax. */
static int nx_logs_cli(int argc, char **argv)
{
    const char *state_dir = NULL;
    const char *unit_dir = NULL;
    const char *file = NULL;
    const char *safe_argv[40];
    char default_file[2u * NX_PATH_MAX];
    int safe_n = 0;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            (void)fprintf(stdout,
                          "usage: %s [--unit-dir=DIR | --state-dir=DIR] [log query options]\n"
                          "\n"
                          "Reads the runtime log with nx-log-compatible filters. Without --file, the\n"
                          "path is\n"
                          "DIR/.nexora-state/runtime.log for --unit-dir, DIR/runtime.log for\n"
                          "--state-dir, or ./.nexora-state/runtime.log by default.\n"
                          "Filters: --unit, --source, --level, --since, --until, -n, --follow, --json.\n",
                          argv[0]);
            return 0;
        }
        if (strncmp(argv[i], "--unit-dir=", 11) == 0) {
            unit_dir = argv[i] + 11;
            continue;
        }
        if (strncmp(argv[i], "--state-dir=", 12) == 0) {
            state_dir = argv[i] + 12;
            continue;
        }
        if (strcmp(argv[i], "-f") == 0 || strcmp(argv[i], "--file") == 0) {
            file = (i + 1 < argc) ? argv[i + 1] : "";
        }
        if (safe_n >= (int)(sizeof(safe_argv) / sizeof(safe_argv[0]) - 4)) {
            (void)fprintf(stderr, "nx logs: too many arguments\n");
            return 2;
        }
        safe_argv[safe_n++] = argv[i];
    }
    if (state_dir != NULL && unit_dir != NULL) {
        (void)fprintf(stderr,
                      "nx logs: use only one of --unit-dir or --state-dir\n");
        return 2;
    }
    safe_argv[safe_n] = NULL;
    if (file == NULL) {
        if (state_dir != NULL) {
            if (!nx_join_path(default_file, sizeof(default_file), state_dir, "/runtime.log")) {
                (void)fprintf(stderr, "nx logs: state directory path is too long\n");
                return 2;
            }
        } else if (unit_dir != NULL) {
            if (!nx_join_path(default_file, sizeof(default_file), unit_dir,
                              "/.nexora-state/runtime.log")) {
                (void)fprintf(stderr, "nx logs: unit directory path is too long\n");
                return 2;
            }
        } else {
            (void)snprintf(default_file, sizeof(default_file), "%s",
                           "./.nexora-state/runtime.log");
        }
        /* Prepend the default before the caller's options. */
        if (safe_n + 2 >= (int)(sizeof(safe_argv) / sizeof(safe_argv[0]))) {
            (void)fprintf(stderr, "nx logs: too many arguments\n");
            return 2;
        }
        memmove(&safe_argv[2], &safe_argv[0], (size_t)safe_n * sizeof(safe_argv[0]));
        safe_argv[0] = "--file";
        safe_argv[1] = default_file;
        safe_n += 2;
        safe_argv[safe_n] = NULL;
    }
    {
        char *child_argv[40];
        int n = 0;

        child_argv[n++] = (char *)"nx-log";
        for (i = 0; i < safe_n; i++) {
            child_argv[n++] = (char *)safe_argv[i];
        }
        child_argv[n] = NULL;
        return nx_log_cli(n, child_argv);
    }
}

static int nx_delegate(const nx_subcommand *command, int argc, char **argv)
{
    char path[NX_PATH_MAX];
    char *child_argv[32];
    int i;

    if (command->run != NULL) {
        return command->run(argc - 1, argv + 1);
    }
    if (command->binary == NULL) {
        (void)fprintf(stderr, "nx: %s has no implementation\n", command->command);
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
    int shutdown_alias = nx_shutdown_alias_kind(argv[0]);

    if (shutdown_alias != NX_SHUTDOWN_ALIAS_NONE) {
        return nx_shutdown_alias_cli(shutdown_alias, argc, argv);
    }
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
    if (strcmp(argv[1], "logs") == 0) {
        return nx_logs_cli(argc - 1, argv + 1);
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
