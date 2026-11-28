/* RESERVED INTERFACE - NOT IMPLEMENTED.
 *
 * Future shutdown / restart coordination. Nexora never reboots or powers off
 * the machine in this phase; the entry points return NX_ERR_UNSUPPORTED. */
#ifndef NEXORA_PID1_SHUTDOWN_H
#define NEXORA_PID1_SHUTDOWN_H

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_PID1_SHUTDOWN_POWEROFF = 0,
    NX_PID1_SHUTDOWN_REBOOT,
    NX_PID1_SHUTDOWN_HALT
} nx_pid1_shutdown_mode;

/* Reserved. Returns NX_ERR_UNSUPPORTED. */
nx_error nx_pid1_shutdown_request(nx_pid1_shutdown_mode mode, unsigned timeout_ms);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_SHUTDOWN_H */
