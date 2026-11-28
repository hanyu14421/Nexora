#define _POSIX_C_SOURCE 200809L

#include "nexora/runtime/runtime.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(const char *argv0)
{
    (void)fprintf(stderr,
                  "usage: %s <unit-dir> [control-socket]\n"
                  "       %s --unit-dir=DIR [--control=PATH] [--state-dir=DIR] [--log=FILE]\n"
                  "          [--log-level=debug|info|notice|warn|error] [--log-unit=UNIT]\n"
                  "          [--log-module=MODULE]\n"
                  "Runs Service, Socket and Timer units in one loop. The control socket "
                  "is an Unix stream (NXIPC/1). Logs default to <state>/runtime.log; "
                  "--log=- writes to stdout and --log=none disables them.\n",
                  argv0, argv0);
}

static bool join_path(char *out, size_t cap, const char *base, const char *suffix)
{
    size_t base_len = strlen(base);
    size_t suffix_len = strlen(suffix);

    if (base_len + suffix_len >= cap) {
        return false;
    }
    memcpy(out, base, base_len);
    memcpy(out + base_len, suffix, suffix_len + 1);
    return true;
}

static bool option(const char *arg, const char *prefix, const char **out)
{
    size_t len = strlen(prefix);

    if (strncmp(arg, prefix, len) == 0) {
        *out = arg + len;
        return true;
    }
    return false;
}

int main(int argc, char **argv)
{
    nx_runtime runtime;
    struct sigaction sa;
    const char *unit_dir = NULL;
    const char *control = NULL;
    const char *state_dir = NULL;
    const char *log_path = NULL;
    const char *log_unit = NULL;
    const char *log_module = NULL;
    nx_log_level log_level = NX_LOG_INFO;
    char default_control[640];
    char default_state[640];
    char default_log[640];
    int positional = 0;
    int i;
    nx_error err;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        }
        if (strncmp(argv[i], "--log-level=", 12) == 0) {
            const char *v = argv[i] + 12;
            if (strcmp(v, "debug") == 0) {
                log_level = NX_LOG_DEBUG;
            } else if (strcmp(v, "info") == 0) {
                log_level = NX_LOG_INFO;
            } else if (strcmp(v, "notice") == 0) {
                log_level = NX_LOG_NOTICE;
            } else if (strcmp(v, "warn") == 0) {
                log_level = NX_LOG_WARN;
            } else if (strcmp(v, "error") == 0) {
                log_level = NX_LOG_ERROR;
            } else {
                usage(argv[0]);
                return 2;
            }
            continue;
        }
        if (option(argv[i], "--log-unit=", &log_unit) ||
            option(argv[i], "--log-module=", &log_module)) {
            continue;
        }
        if (option(argv[i], "--unit-dir=", &unit_dir) ||
            option(argv[i], "--control=", &control) ||
            option(argv[i], "--state-dir=", &state_dir) ||
            option(argv[i], "--log=", &log_path)) {
            continue;
        }
        if (argv[i][0] == '-') {
            usage(argv[0]);
            return 2;
        }
        if (positional == 0) {
            unit_dir = argv[i];
        } else if (positional == 1) {
            control = argv[i];
        } else {
            usage(argv[0]);
            return 2;
        }
        positional++;
    }
    if (unit_dir == NULL) {
        usage(argv[0]);
        return 2;
    }
    if (state_dir == NULL) {
        if (!join_path(default_state, sizeof(default_state), unit_dir, "/.nexora-state")) {
            (void)fprintf(stderr, "unit directory path is too long\n");
            return 2;
        }
        state_dir = default_state;
    }
    /* The default log lives inside the state directory. Create it before
     * nx_runtime_load() opens the sink; nx_runtime_start() accepts EEXIST. */
    if (mkdir(state_dir, 0700) != 0 && errno != EEXIST) {
        (void)fprintf(stderr, "cannot create state directory '%s': %s\n", state_dir,
                      strerror(errno));
        return 1;
    }
    if (log_path == NULL) {
        if (!join_path(default_log, sizeof(default_log), state_dir, "/runtime.log")) {
            (void)fprintf(stderr, "state directory path is too long\n");
            return 2;
        }
        log_path = default_log;
    }
    if (control == NULL) {
        if (!join_path(default_control, sizeof(default_control), state_dir, "/control.sock")) {
            (void)fprintf(stderr, "state directory path is too long\n");
            return 2;
        }
        control = default_control;
    }
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, unit_dir, state_dir, log_path, control);
    if (err != NX_OK) {
        (void)fprintf(stderr, "runtime load failed: %s\n", nx_runtime_error(&runtime));
        nx_runtime_close(&runtime);
        return 1;
    }
    err = nx_runtime_start(&runtime);
    if (err != NX_OK) {
        (void)fprintf(stderr, "runtime start failed: %s\n", nx_runtime_error(&runtime));
        nx_runtime_close(&runtime);
        return 1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    nx_runtime_set_log_filter(&runtime, log_level, log_unit, log_module);
    (void)printf("runtime ready: services=%zu control=%s\n",
                 nx_runtime_service_count(&runtime), control);
    while (!g_stop) {
        err = nx_runtime_step(&runtime, 100);
        if (err != NX_OK) {
            (void)fprintf(stderr, "runtime step failed: %s\n", nx_runtime_error(&runtime));
            break;
        }
    }
    (void)nx_runtime_stop(&runtime);
    nx_runtime_close(&runtime);
    return err == NX_OK ? 0 : 1;
}
