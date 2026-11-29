/* PID 1 final shutdown action.
 *
 * The runtime stops services and closes its loop first; this module performs
 * the last, irreversible step. It deliberately does not kill every process:
 * the Service Manager owns that ordered stop. On a host, a failed reboot()
 * must never be followed by returning from PID 1 (that would panic the kernel),
 * so the caller parks instead. */
#ifndef NEXORA_PID1_SHUTDOWN_H
#define NEXORA_PID1_SHUTDOWN_H

#include <stddef.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_PID1_SHUTDOWN_POWEROFF = 0,
    NX_PID1_SHUTDOWN_REBOOT,
    NX_PID1_SHUTDOWN_HALT
} nx_pid1_shutdown_mode;

/* Parse "poweroff" / "reboot" / "halt". */
nx_error nx_pid1_shutdown_mode_parse(const char *text, nx_pid1_shutdown_mode *mode);
const char *nx_pid1_shutdown_mode_name(nx_pid1_shutdown_mode mode);

/* Terminate every other process visible in this PID namespace before the
 * final reboot. Sends SIGTERM, reaps exited children, waits up to timeout_ms,
 * then sends SIGKILL and drains again. Requires PID 1. When /proc is not
 * mounted for this PID namespace, the wait falls back to a bounded sleep
 * because /proc/1 would otherwise describe the host init. Returns NX_OK when
 * the convergence window is over; `reaped` counts children this call
 * collected. */
nx_error nx_pid1_shutdown_converge(unsigned timeout_ms, size_t *reaped);

/* Requires PID 1. The caller has already stopped services and converged
 * remaining processes. timeout_ms bounds the final sync() so a stuck flush
 * cannot hang shutdown forever; 0 means no bound.
 *
 * On host success the kernel does not return. A PID namespace init is a
 * container init, not the host's: it never calls reboot(), even if a nested
 * user namespace grants CAP_SYS_BOOT. It syncs and returns NX_OK so the
 * caller can exit and let the container stop. A host-init failure parks in
 * pause() instead of returning. */
nx_error nx_pid1_shutdown_request(nx_pid1_shutdown_mode mode, unsigned timeout_ms);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_SHUTDOWN_H */
