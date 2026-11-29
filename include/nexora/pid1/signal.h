/* PID 1 signal ownership and forwarding.
 *
 * PID 1 must not die from a stray default-action signal. Install blocks every
 * signal except SIGCHLD/SIGTERM/SIGINT/SIGPWR, records the terminating
 * signals for the single-threaded runtime loop, and leaves SIGCHLD waitable so
 * the Service Manager keeps its exact-child ownership. */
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

/* Requires PID 1; ordinary processes get NX_ERR_UNSUPPORTED. Idempotent. */
nx_error nx_pid1_signal_install(void);

/* Return the last recorded termination signal (0 when none), then clear it.
 * Safe to call from the main loop, never from a signal handler. */
int nx_pid1_signal_take(void);

/* Inspect a pending termination signal without clearing it. Used by the
 * recovery prompt so a blocking console read can yield to PID 1 shutdown. */
int nx_pid1_signal_peek(void);

/* Forward a signal now. SERVICE requires a positive pid other than PID 1;
 * ALL uses kill(-1) and is therefore restricted to PID 1. */
nx_error nx_pid1_signal_forward_request(const nx_pid1_signal_forward *request);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_SIGNAL_H */
