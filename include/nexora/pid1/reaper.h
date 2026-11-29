/* PID 1 orphan reaping.
 *
 * PID 1 inherits every orphaned descendant in its PID namespace. The Service
 * Manager still owns its tracked children by exact PID, so the reaper must
 * consult an ownership filter before waitpid(): reaping a managed leader
 * would turn the manager's later wait into ECHILD. */
#ifndef NEXORA_PID1_REAPER_H
#define NEXORA_PID1_REAPER_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Return true when `pid` is a child the Service Manager will reap itself. */
typedef bool (*nx_pid1_reap_owned_fn)(pid_t pid, void *ctx);

/* Arm orphan reaping. Requires PID 1; ordinary processes get
 * NX_ERR_UNSUPPORTED. The filter is mandatory and may be updated on a
 * subsequent successful call. */
nx_error nx_pid1_reaper_start(nx_pid1_reap_owned_fn owned, void *ctx);

/* Reap waitable children that the ownership filter does not claim. Counts
 * only children actually reaped by this call. A managed child at the head of
 * the wait queue stops this pass without being touched; the next call retries.
 * Requires a prior start and PID 1. */
nx_error nx_pid1_reap_orphans(size_t *reaped);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_REAPER_H */
