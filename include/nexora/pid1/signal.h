/* RESERVED INTERFACE - NOT IMPLEMENTED.
 *
 * Future PID 1 signal ownership and forwarding. Nothing here installs a
 * handler or forwards a signal today; every entry point returns
 * NX_ERR_UNSUPPORTED. */
#ifndef NEXORA_PID1_SIGNAL_H
#define NEXORA_PID1_SIGNAL_H

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_PID1_SIGNAL_TARGET_SERVICE = 0,
    NX_PID1_SIGNAL_TARGET_ALL,
    NX_PID1_SIGNAL_TARGET_UNKNOWN
} nx_pid1_signal_target;

typedef struct {
    int signal_number;
    nx_pid1_signal_target target;
    int target_pid; /* used only for NX_PID1_SIGNAL_TARGET_SERVICE */
} nx_pid1_signal_forward;

/* Reserved. Returns NX_ERR_UNSUPPORTED. */
nx_error nx_pid1_signal_install(void);

/* Reserved. Returns NX_ERR_UNSUPPORTED. */
nx_error nx_pid1_signal_forward_request(const nx_pid1_signal_forward *request);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_SIGNAL_H */
