/* RESERVED INTERFACE - NOT IMPLEMENTED.
 *
 * This declares where the future PID 1 bootstrap sequence will live. Hiring
 * nothing yet is intentional: every function here returns NX_ERR_UNSUPPORTED
 * and performs no work, so no caller can mistake it for a working early boot
 * stage. See docs/pid1-reserved.md. */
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
    bool adopt_orphans;
    bool install_signal_handlers;
    unsigned stop_timeout_ms;
} nx_pid1_bootstrap_config;

/* Reserved. Returns NX_ERR_UNSUPPORTED. */
nx_error nx_pid1_bootstrap(const nx_pid1_bootstrap_config *config, nx_pid1_stage *stage);

/* Reserved. Returns NX_ERR_UNSUPPORTED. */
nx_error nx_pid1_transition(nx_pid1_stage from, nx_pid1_stage to);

const char *nx_pid1_stage_name(nx_pid1_stage stage);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_BOOTSTRAP_H */
