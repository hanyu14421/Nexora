/* PID 1 bootstrap.
 *
 * The early stage is now implemented: it verifies PID 1 ownership, mounts the
 * minimal pseudo-filesystems, and reports boot progress on the console.
 * Signal forwarding, orphan adoption and shutdown remain reserved; orphan
 * reaping itself lives in reaper.h. */
#ifndef NEXORA_PID1_BOOTSTRAP_H
#define NEXORA_PID1_BOOTSTRAP_H

#include <stdbool.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_PID1_STAGE_NONE = 0,
    NX_PID1_STAGE_EARLY,     /* before services: mounts, signals, reaper */
    NX_PID1_STAGE_SERVICES,  /* services starting */
    NX_PID1_STAGE_RUNNING,   /* steady state */
    NX_PID1_STAGE_SHUTDOWN   /* ordered stop */
} nx_pid1_stage;

typedef struct {
    bool adopt_orphans;          /* reserved; must stay false for now */
    bool install_signal_handlers;/* reserved; must stay false for now */
    unsigned stop_timeout_ms;
    bool skip_early_mounts;      /* tests/explicit opt-out of /proc,/sys,/dev,/run */
    const char *console_path;    /* NULL: /dev/console -> /dev/tty -> stderr */
} nx_pid1_bootstrap_config;

/* Runs the early stage. Returns NX_ERR_UNSUPPORTED when the caller is not
 * PID 1; required mount failures are NX_ERR_IO/NX_ERR_PERMISSION. On success
 * *stage becomes NX_PID1_STAGE_EARLY. */
nx_error nx_pid1_bootstrap(const nx_pid1_bootstrap_config *config, nx_pid1_stage *stage);

/* Validates the legal forward stage order and idempotent same-stage calls.
 * Invalid jumps return NX_ERR_CONFLICT; NONE cannot be a destination. */
nx_error nx_pid1_transition(nx_pid1_stage from, nx_pid1_stage to);

const char *nx_pid1_stage_name(nx_pid1_stage stage);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_BOOTSTRAP_H */
