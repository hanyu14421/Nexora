#define _POSIX_C_SOURCE 200809L

#include "shutdown-alias.h"
#include "nx-ctl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NX_SYSTEM_CONTROL "/run/nexora/control.sock"
#define NX_ALIAS_ARGS_MAX 32

static const char *base_name(const char *argv0)
{
    const char *slash;

    if (argv0 == NULL) {
        return "";
    }
    slash = strrchr(argv0, '/');
    return slash == NULL ? argv0 : slash + 1;
}

int nx_shutdown_alias_kind(const char *argv0)
{
    const char *name = base_name(argv0);

    if (strcmp(name, "poweroff") == 0) {
        return NX_SHUTDOWN_ALIAS_POWEROFF;
    }
    if (strcmp(name, "reboot") == 0) {
        return NX_SHUTDOWN_ALIAS_REBOOT;
    }
    if (strcmp(name, "halt") == 0) {
        return NX_SHUTDOWN_ALIAS_HALT;
    }
    if (strcmp(name, "shutdown") == 0) {
        return NX_SHUTDOWN_ALIAS_SHUTDOWN;
    }
    return NX_SHUTDOWN_ALIAS_NONE;
}

static int alias_help(int kind, const char *argv0)
{
    const char *action = kind == NX_SHUTDOWN_ALIAS_REBOOT   ? "reboot"
                         : kind == NX_SHUTDOWN_ALIAS_HALT ? "halt"
                                                          : "poweroff";

    (void)fprintf(stdout,
                  "usage: %s [--control=PATH | --state-dir=DIR | --unit-dir=DIR]\n"
                  "\n"
                  "Sends the NXIPC/1 shutdown request `%s` to nx-runtime. The default\n"
                  "control socket is %s; NEXORA_CONTROL overrides it. This command never\n"
                  "calls reboot(2) or signals PID 1 directly.\n",
                  argv0, action, NX_SYSTEM_CONTROL);
    return 0;
}

int nx_shutdown_alias_cli(int kind, int argc, char **argv)
{
    char *ctl_argv[NX_ALIAS_ARGS_MAX];
    const char *control_env;
    char control_option[512];
    const char *action = "poweroff";
    const char *path_option = NULL;
    int n = 0;
    int i;

    if (kind == NX_SHUTDOWN_ALIAS_REBOOT) {
        action = "reboot";
    } else if (kind == NX_SHUTDOWN_ALIAS_HALT) {
        action = "halt";
    }
    ctl_argv[n++] = argv[0];
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 ||
            (kind != NX_SHUTDOWN_ALIAS_SHUTDOWN && strcmp(argv[i], "-h") == 0)) {
            return alias_help(kind, argv[0]);
        }
        if (strncmp(argv[i], "--control=", 10) == 0 ||
            strncmp(argv[i], "--state-dir=", 12) == 0 ||
            strncmp(argv[i], "--unit-dir=", 11) == 0) {
            if (n >= NX_ALIAS_ARGS_MAX - 4) {
                (void)fprintf(stderr, "%s: too many arguments\n", argv[0]);
                return 2;
            }
            ctl_argv[n++] = argv[i];
            path_option = argv[i];
            continue;
        }
        if (kind == NX_SHUTDOWN_ALIAS_SHUTDOWN && strcmp(argv[i], "-r") == 0) {
            action = "reboot";
            continue;
        }
        if (kind == NX_SHUTDOWN_ALIAS_SHUTDOWN &&
            (strcmp(argv[i], "--halt") == 0 || strcmp(argv[i], "-h") == 0)) {
            action = "halt";
            continue;
        }
        if (kind == NX_SHUTDOWN_ALIAS_SHUTDOWN && strcmp(argv[i], "-p") == 0) {
            action = "poweroff";
            continue;
        }
        (void)fprintf(stderr, "%s: unknown option '%s'\n", argv[0], argv[i]);
        (void)alias_help(kind, argv[0]);
        return 2;
    }
    if (path_option == NULL) {
        control_env = getenv("NEXORA_CONTROL");
        if (control_env != NULL && control_env[0] != '\0') {
            if (strlen(control_env) + 12u > sizeof(control_option)) {
                (void)fprintf(stderr, "%s: NEXORA_CONTROL is too long\n", argv[0]);
                return 2;
            }
            (void)snprintf(control_option, sizeof(control_option), "--control=%s",
                           control_env);
            ctl_argv[n++] = control_option;
        } else {
            ctl_argv[n++] = (char *)"--control=" NX_SYSTEM_CONTROL;
        }
    }
    ctl_argv[n++] = (char *)"shutdown";
    ctl_argv[n++] = (char *)action;
    ctl_argv[n] = NULL;
    return nx_ctl_cli(n, ctl_argv);
}
