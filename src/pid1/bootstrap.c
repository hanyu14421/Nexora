/* RESERVED INTERFACE - NOT IMPLEMENTED.
 *
 * See include/nexora/pid1/bootstrap.h. This file exists so that the future
 * implementation has a fixed home; it intentionally contains no boot logic. */
#include "nexora/pid1/bootstrap.h"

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
    (void)config;
    (void)stage;
    return NX_ERR_UNSUPPORTED;
}

nx_error nx_pid1_transition(nx_pid1_stage from, nx_pid1_stage to)
{
    (void)from;
    (void)to;
    return NX_ERR_UNSUPPORTED;
}
