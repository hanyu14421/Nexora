#define _POSIX_C_SOURCE 200809L

#include "runtime-main.h"

#include "recovery-prompt.h"
#include "nexora/runtime/runtime.h"

#include "nexora/pid1/bootstrap.h"
#include "nexora/pid1/cgroup.h"
#include "nexora/pid1/console.h"
#include "nexora/pid1/environment.h"
#include "nexora/pid1/reaper.h"
#include "nexora/pid1/shutdown.h"
#include "nexora/pid1/signal.h"

#include <errno.h>
#include <stdbool.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_stop_signal = 0;

static void on_signal(int sig)
{
    g_stop_signal = sig;
    g_stop = 1;
}

static void usage(const char *argv0)
{
    (void)fprintf(stderr,
                  "usage: %s <unit-dir> [control-socket]\n"
                  "       %s --unit-dir=DIR [--control=PATH] [--state-dir=DIR] [--log=FILE]\n"
                  "          [--log-level=debug|info|notice|warn|error] [--log-unit=UNIT]\n"
                  "          [--log-module=MODULE] [--shutdown=poweroff|reboot|halt]\n"
                  "          [--boot=UNIT|none] [--recovery=UNIT|none]\n"
                  "          [--recovery-mode=auto|prompt]\n"
                  "Runs Service, Socket and Timer units in one loop. The control socket "
                  "is an Unix stream (NXIPC/1). Logs default to <state>/runtime.log; "
                  "--log=- writes to stdout and --log=none disables them. In PID 1 mode "
                  "--shutdown selects the final action after an orderly stop. A unit named "
                  "boot is started as the PID 1 boot target when present; recovery names a "
                  "Dinit-style fallback service for a failed boot transaction; --recovery-mode=prompt\n"
                  "shows a console menu on host PID 1.\n",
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

static bool runtime_pid1_owns_pid(pid_t pid, void *ctx)
{
    nx_runtime *runtime = ctx;

    return nx_manager_owns_pid(&runtime->manager, pid);
}

static int runtime_main_impl(int argc, char **argv, bool require_pid1)
{
    nx_runtime runtime;
    struct sigaction sa;
    const char *unit_dir = NULL;
    const char *control = NULL;
    const char *state_dir = NULL;
    const char *log_path = NULL;
    const char *log_unit = NULL;
    const char *log_module = NULL;
    const char *boot_arg = NULL;
    const char *recovery_arg = NULL;
    const char *recovery_mode_arg = NULL;
    const char *boot_name = NULL;
    const char *recovery_name = NULL;
    bool boot_explicit = false;
    bool recovery_explicit = false;
    bool recovery_prompt_mode = false;
    nx_log_level log_level = NX_LOG_INFO;
    nx_pid1_stage pid1_stage = NX_PID1_STAGE_NONE;
    nx_pid1_console boot_console = {-1, false};
    nx_pid1_shutdown_mode shutdown_mode = NX_PID1_SHUTDOWN_POWEROFF;
    bool shutdown_explicit = false;
    bool boot_console_open = false;
    bool boot_failure_logged = false;
    bool recovery_logged = false;
    bool recovery_done_logged = false;
    bool host_init = false;
    bool pid1_mode = getpid() == 1;
    char default_control[640];
    char default_state[640];
    char default_log[640];
    int positional = 0;
    int i;
    nx_error err;
    nx_error stop_err;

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
        if (option(argv[i], "--boot=", &boot_arg)) {
            boot_explicit = true;
            continue;
        }
        if (option(argv[i], "--recovery=", &recovery_arg)) {
            recovery_explicit = true;
            continue;
        }
        if (option(argv[i], "--recovery-mode=", &recovery_mode_arg)) {
            if (strcmp(recovery_mode_arg, "prompt") == 0) {
                recovery_prompt_mode = true;
            } else if (strcmp(recovery_mode_arg, "auto") != 0) {
                (void)fprintf(stderr, "invalid recovery mode: %s\n", recovery_mode_arg);
                usage(argv[0]);
                return 2;
            }
            continue;
        }
        {
            const char *shutdown_text = NULL;

            if (option(argv[i], "--shutdown=", &shutdown_text)) {
                if (nx_pid1_shutdown_mode_parse(shutdown_text, &shutdown_mode) != NX_OK) {
                    usage(argv[0]);
                    return 2;
                }
                shutdown_explicit = true;
                continue;
            }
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
    if (require_pid1 && !pid1_mode) {
        (void)fprintf(stderr, "%s: PID 1 entry point requires pid 1 (current pid=%ld)\n",
                      argv[0], (long)getpid());
        return 2;
    }
    if (pid1_mode) {
        err = nx_pid1_signal_install();
        if (err != NX_OK) {
            (void)fprintf(stderr, "pid1 signal setup failed: %s\n", nx_error_name(err));
            return 1;
        }
    }
    if (pid1_mode) {
        nx_pid1_bootstrap_config boot_config;

        memset(&boot_config, 0, sizeof(boot_config));
        boot_config.stop_timeout_ms = 2000;
        err = nx_pid1_bootstrap(&boot_config, &pid1_stage);
        if (err != NX_OK) {
            (void)fprintf(stderr, "pid1 early bootstrap failed: %s\n", nx_error_name(err));
            return 1;
        }
        if (nx_pid1_transition(pid1_stage, NX_PID1_STAGE_SERVICES) != NX_OK) {
            (void)fprintf(stderr, "pid1 stage transition failed\n");
            return 1;
        }
        pid1_stage = NX_PID1_STAGE_SERVICES;
        if (nx_pid1_console_open(&boot_console, NULL) == NX_OK) {
            boot_console_open = true;
        }
        nx_pid1_console_write(&boot_console, "[services] loading units from %s\n", unit_dir);
        {
            nx_pid1_identity identity;

            nx_pid1_identity_init(&identity);
            if (nx_pid1_identity_detect(NULL, NULL, &identity) == NX_OK &&
                identity.scope == NX_PID_SCOPE_HOST_INIT) {
                host_init = true;
            }
        }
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
        if (boot_console_open) {
            nx_pid1_console_close(&boot_console);
        }
        return 1;
    }
    if (boot_explicit) {
        boot_name = boot_arg;
    } else if (pid1_mode && nx_manager_find_const(&runtime.manager, "boot") != NULL) {
        boot_name = "boot";
    }
    if (boot_name != NULL && strcmp(boot_name, "none") == 0) {
        boot_name = NULL;
    }
    if (recovery_explicit) {
        recovery_name = recovery_arg;
    } else if (boot_name != NULL &&
               nx_manager_find_const(&runtime.manager, "recovery") != NULL) {
        recovery_name = "recovery";
    }
    if (recovery_name != NULL && strcmp(recovery_name, "none") == 0) {
        recovery_name = NULL;
    }
    if (pid1_mode && !host_init) {
        /* Dinit only offers recovery as system manager. A namespace init
         * exits when its services stop; it must not open a host recovery
         * shell or call reboot. */
        recovery_name = NULL;
    }
    if (boot_name != NULL || recovery_name != NULL) {
        err = nx_runtime_configure_boot(&runtime, boot_name, recovery_name);
        if (err != NX_OK) {
            if (pid1_mode) {
                nx_pid1_console_write(&boot_console, "[boot] configuration failed: %s\n",
                                      nx_error_name(err));
            }
            (void)fprintf(stderr, "boot/recovery configuration failed: %s\n",
                          nx_error_name(err));
            nx_runtime_close(&runtime);
            if (boot_console_open) {
                nx_pid1_console_close(&boot_console);
            }
            return 1;
        }
        if (recovery_prompt_mode && pid1_mode && host_init) {
            nx_runtime_set_recovery_prompt(&runtime, nx_recovery_prompt_console,
                                           &boot_console);
        }
    }
    if (pid1_mode) {
        char cgroup_root[NX_PID1_CGROUP_PATH_MAX];
        char cgroup_scope[NX_PID1_CGROUP_PATH_MAX];
        nx_error cgroup_err;

        nx_pid1_console_write(&boot_console, "[services] loaded %zu unit(s)\n",
                              nx_runtime_service_count(&runtime));
        cgroup_err = nx_pid1_cgroup_scope_setup(cgroup_root, sizeof(cgroup_root),
                                                cgroup_scope, sizeof(cgroup_scope));
        if (cgroup_err == NX_OK) {
            nx_manager_set_cgroup_root(&runtime.manager, cgroup_root);
            nx_pid1_console_write(&boot_console, "[cgroup] adopted into %s\n",
                                  cgroup_scope);
        } else {
            nx_pid1_console_write(&boot_console,
                                  "[cgroup] init.scope unavailable: %s\n",
                                  nx_error_name(cgroup_err));
        }
        err = nx_pid1_reaper_start(runtime_pid1_owns_pid, &runtime);
        if (err != NX_OK) {
            nx_pid1_console_write(&boot_console, "[reaper] start failed: %s\n",
                                  nx_error_name(err));
            (void)fprintf(stderr, "pid1 reaper start failed: %s\n", nx_error_name(err));
            nx_runtime_close(&runtime);
            if (boot_console_open) {
                nx_pid1_console_close(&boot_console);
            }
            return 1;
        }
        nx_pid1_console_write(&boot_console, "[reaper] tracking orphan exits\n");
    }
    err = nx_runtime_start(&runtime);
    if (err != NX_OK) {
        if (pid1_mode) {
            nx_pid1_console_write(&boot_console, "[services] start failed: %s\n",
                                  nx_runtime_error(&runtime));
        }
        (void)fprintf(stderr, "runtime start failed: %s\n", nx_runtime_error(&runtime));
        nx_runtime_close(&runtime);
        if (boot_console_open) {
            nx_pid1_console_close(&boot_console);
        }
        return 1;
    }
    if (!pid1_mode) {
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        (void)sigaction(SIGINT, &sa, NULL);
        (void)sigaction(SIGTERM, &sa, NULL);
    }
    nx_runtime_set_log_filter(&runtime, log_level, log_unit, log_module);
    (void)printf("runtime ready: services=%zu control=%s\n",
                 nx_runtime_service_count(&runtime), control);
    if (boot_name != NULL) {
        if (pid1_mode) {
            nx_pid1_console_write(&boot_console, "[boot] starting %s\n", boot_name);
        }
        err = nx_runtime_start_boot(&runtime);
        if (err != NX_OK) {
            if (pid1_mode) {
                nx_pid1_console_write(&boot_console, "[boot] start request failed: %s\n",
                                      nx_error_name(err));
            }
            (void)fprintf(stderr, "boot start request failed: %s\n", nx_error_name(err));
        }
    }
    if (pid1_mode) {
        if (nx_pid1_transition(pid1_stage, NX_PID1_STAGE_RUNNING) == NX_OK) {
            pid1_stage = NX_PID1_STAGE_RUNNING;
        }
        nx_pid1_console_write(&boot_console,
                              "[running] services=%zu control=%s\n",
                              nx_runtime_service_count(&runtime), control);
    }
    while (!g_stop) {
        if (runtime.shutdown_requested) {
            break;
        }
        if (pid1_mode) {
            int sig = nx_pid1_signal_take();

            if (sig != 0) {
                g_stop_signal = sig;
                break;
            }
        }
        err = nx_runtime_step(&runtime, 100);
        if (err != NX_OK) {
            (void)fprintf(stderr, "runtime step failed: %s\n", nx_runtime_error(&runtime));
            break;
        }
        if (pid1_mode) {
            size_t reaped = 0;
            nx_error reap_err = nx_pid1_reap_orphans(&reaped);

            if (reap_err != NX_OK) {
                nx_pid1_console_write(&boot_console, "[reaper] reap failed: %s\n",
                                      nx_error_name(reap_err));
                err = reap_err;
                break;
            }
            if (reaped > 0) {
                nx_pid1_console_write(&boot_console, "[reaper] reaped %zu orphan(s)\n",
                                      reaped);
            }
            if (runtime.boot_failed && !boot_failure_logged) {
                nx_pid1_console_write(&boot_console, "[boot] failed: %s\n",
                                      nx_runtime_recovery_reason(&runtime));
                boot_failure_logged = true;
            }
            if (nx_runtime_recovery_active(&runtime) && !recovery_logged) {
                nx_pid1_console_write(&boot_console, "[recovery] starting %s: %s\n",
                                      runtime.recovery_unit,
                                      nx_runtime_recovery_reason(&runtime));
                recovery_logged = true;
            }
            if (runtime.recovery_done && !recovery_done_logged) {
                nx_pid1_console_write(&boot_console,
                                      "[recovery] ended; use the control plane for the "
                                      "next action\n");
                recovery_done_logged = true;
            }
        }
    }
    if (pid1_mode) {
        if (nx_pid1_transition(pid1_stage, NX_PID1_STAGE_SHUTDOWN) == NX_OK) {
            pid1_stage = NX_PID1_STAGE_SHUTDOWN;
        }
        nx_pid1_console_write(&boot_console, "[shutdown] stopping services\n");
    }
    stop_err = nx_runtime_stop(&runtime);
    nx_runtime_close(&runtime);
    if (pid1_mode && (g_stop_signal != 0 || runtime.shutdown_requested)) {
        if (runtime.shutdown_requested) {
            nx_pid1_shutdown_mode requested_mode = NX_PID1_SHUTDOWN_POWEROFF;

            if (nx_pid1_shutdown_mode_parse(runtime.shutdown_action, &requested_mode) ==
                NX_OK) {
                shutdown_mode = requested_mode;
            }
        } else if (g_stop_signal == SIGINT && !shutdown_explicit) {
            shutdown_mode = NX_PID1_SHUTDOWN_REBOOT;
        }
        if (stop_err == NX_OK) {
            size_t reaped = 0;
            nx_error converge_err = nx_pid1_shutdown_converge(2000, &reaped);

            if (converge_err == NX_OK) {
                nx_pid1_console_write(&boot_console,
                                      "[shutdown] converged reaped=%zu\n", reaped);
            } else {
                nx_pid1_console_write(&boot_console,
                                      "[shutdown] convergence failed: %s\n",
                                      nx_error_name(converge_err));
            }
        } else {
            nx_pid1_console_write(&boot_console,
                                  "[shutdown] service stop incomplete; skip convergence\n");
        }
        nx_pid1_console_write(&boot_console, "[shutdown] services stopped; action=%s\n",
                              nx_pid1_shutdown_mode_name(shutdown_mode));
        err = nx_pid1_shutdown_request(shutdown_mode, 5000);
        if (err != NX_OK) {
            nx_pid1_console_write(&boot_console, "[shutdown] final action failed: %s\n",
                                  nx_error_name(err));
        }
    }
    if (boot_console_open) {
        nx_pid1_console_close(&boot_console);
    }
    return err == NX_OK ? 0 : 1;
}

static nx_pid_scope runtime_scope_snapshot(void)
{
    nx_pid1_identity identity;

    nx_pid1_identity_init(&identity);
    if (nx_pid1_identity_detect(NULL, NULL, &identity) != NX_OK) {
        return NX_PID_SCOPE_UNKNOWN;
    }
    return identity.scope;
}

/* Keep the last-resort guard next to the CLI entry point rather than trusting
 * every bootstrap/load/start error path to remember the host PID 1 rule.
 *
 * Only a scope that was clearly NAMESPACE_INIT at both entry and return may
 * use the container-exit contract. HOST_INIT must park, and UNKNOWN must also
 * park: treating an unreadable namespace as an ordinary process could let the
 * real host init exit and panic the kernel. */
int nx_runtime_main(int argc, char **argv, bool require_pid1)
{
    nx_pid_scope entry_scope = NX_PID_SCOPE_UNKNOWN;
    int result;

    if (getpid() == 1) {
        entry_scope = runtime_scope_snapshot();
    }
    result = runtime_main_impl(argc, argv, require_pid1);
    if (getpid() == 1) {
        nx_pid_scope return_scope = runtime_scope_snapshot();

        if (entry_scope != NX_PID_SCOPE_NAMESPACE_INIT ||
            return_scope != NX_PID_SCOPE_NAMESPACE_INIT) {
            (void)fprintf(stderr,
                          "pid1: runtime returned unexpectedly; scope entry=%s return=%s; "
                          "parking PID 1\n",
                          nx_pid_scope_name(entry_scope),
                          nx_pid_scope_name(return_scope));
            for (;;) {
                (void)pause();
            }
        }
    }
    return result;
}
