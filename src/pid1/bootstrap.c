#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/bootstrap.h"

#include <unistd.h>

#include "nexora/pid1/console.h"
#include "nexora/pid1/environment.h"
#include "nexora/pid1/mount.h"

const char *nx_pid1_stage_name(nx_pid1_stage stage)
{
    switch (stage) {
    case NX_PID1_STAGE_EARLY:
        return "early";
    case NX_PID1_STAGE_SERVICES:
        return "services";
    case NX_PID1_STAGE_RUNNING:
        return "running";
    case NX_PID1_STAGE_SHUTDOWN:
        return "shutdown";
    case NX_PID1_STAGE_NONE:
    default:
        return "none";
    }
}

nx_error nx_pid1_bootstrap(const nx_pid1_bootstrap_config *config, nx_pid1_stage *stage)
{
    nx_pid1_console console;
    nx_error err;
    nx_pid1_identity identity;

    if (config == NULL || stage == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (*stage != NX_PID1_STAGE_NONE && *stage != NX_PID1_STAGE_EARLY) {
        return NX_ERR_CONFLICT;
    }
    if (getpid() != 1) {
        return NX_ERR_UNSUPPORTED;
    }

    err = nx_pid1_console_open(&console, config->console_path);
    if (err != NX_OK) {
        return err;
    }
    nx_pid1_console_write(&console, "Nexora PID 1 boot: early stage\n");
    if (!config->skip_early_mounts) {
        err = nx_pid1_mount_early(&console);
        if (err != NX_OK) {
            nx_pid1_console_write(&console, "Nexora PID 1 boot: early stage failed: %s\n",
                                  nx_error_name(err));
            nx_pid1_console_close(&console);
            return err;
        }
    }

    nx_pid1_identity_init(&identity);
    (void)nx_pid1_identity_detect(NULL, NULL, &identity);
    nx_pid1_console_write(&console,
                          "Nexora PID 1 boot: scope=%s, host_pid1_observable=%s\n",
                          nx_pid_scope_name(identity.scope),
                          identity.host_pid1_observable ? "yes" : "no");

    *stage = NX_PID1_STAGE_EARLY;
    nx_pid1_console_write(&console, "Nexora PID 1 boot: early stage complete\n");
    nx_pid1_console_close(&console);
    return NX_OK;
}

nx_error nx_pid1_transition(nx_pid1_stage from, nx_pid1_stage to)
{
    if (to == NX_PID1_STAGE_NONE) {
        return NX_ERR_CONFLICT;
    }
    if (from == to) {
        return from == NX_PID1_STAGE_NONE ? NX_ERR_CONFLICT : NX_OK;
    }
    if ((from == NX_PID1_STAGE_NONE && to == NX_PID1_STAGE_EARLY) ||
        (from == NX_PID1_STAGE_EARLY && to == NX_PID1_STAGE_SERVICES) ||
        (from == NX_PID1_STAGE_SERVICES && to == NX_PID1_STAGE_RUNNING) ||
        (to == NX_PID1_STAGE_SHUTDOWN &&
         (from == NX_PID1_STAGE_EARLY || from == NX_PID1_STAGE_SERVICES ||
          from == NX_PID1_STAGE_RUNNING))) {
        return NX_OK;
    }
    return NX_ERR_CONFLICT;
}
