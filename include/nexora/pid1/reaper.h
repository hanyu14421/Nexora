/* RESERVED INTERFACE - NOT IMPLEMENTED.
 *
 * Future orphan adoption and zombie reaping for PID 1 mode. The current
 * Service Manager must never call these, and they return NX_ERR_UNSUPPORTED
 * so a missing implementation can never look like a successful reap. */
#ifndef NEXORA_PID1_REAPER_H
#define NEXORA_PID1_REAPER_H

#include <stddef.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Reserved. Returns NX_ERR_UNSUPPORTED and leaves *reaped untouched. */
nx_error nx_pid1_reaper_start(void);

/* Reserved. Returns NX_ERR_UNSUPPORTED and leaves *reaped untouched. */
nx_error nx_pid1_reap_orphans(size_t *reaped);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_REAPER_H */
