/* PID 1 final shutdown action.
 *
 * The runtime stops services and closes its loop first; this module performs
 * the last, irreversible step. It deliberately does not kill every process:
 * the Service Manager owns that ordered stop. On a host, a failed reboot()
 * must never be followed by returning from PID 1 (that would panic the kernel),
 * so the caller parks instead. */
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

/* Parse "poweroff" / "reboot" / "halt". */
nx_error nx_pid1_shutdown_mode_parse(const char *text, nx_pid1_shutdown_mode *mode);
const char *nx_pid1_shutdown_mode_name(nx_pid1_shutdown_mode mode);

/* Requires PID 1. timeout_ms is the caller's service-stop budget and is
 * recorded for diagnostics only; the caller has already stopped services.
 *
 * On success the kernel does not return. If this is a PID namespace init and
 * reboot() lacks privilege (normal in containers), the function returns
 * NX_OK after syncing so the caller can exit and let the container stop. On
 * a host init, failure parks in pause() instead of returning. */
nx_error nx_pid1_shutdown_request(nx_pid1_shutdown_mode mode, unsigned timeout_ms);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_SHUTDOWN_H */
