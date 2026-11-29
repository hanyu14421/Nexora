/* PID 1 early pseudo-filesystem mounts.
 *
 * The plan is deliberately small and idempotent: /proc, /sys, /dev and /run
 * are mounted only when the target is not already the expected filesystem.
 * Existing container-provided mounts are never replaced. */
#ifndef NEXORA_PID1_MOUNT_H
#define NEXORA_PID1_MOUNT_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"
#include "nexora/pid1/console.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *target;
    const char *source;
    const char *fstype;
    unsigned long flags;
    const char *data;
    bool required;
} nx_pid1_mount_spec;

/* Returns the fixed early-boot mount plan. The returned array is read-only. */
const nx_pid1_mount_spec *nx_pid1_early_mounts(size_t *count);

/* Apply the plan. console may be NULL. Required failures stop at the first
 * error; optional failures are reported and do not fail the function.
 * EBUSY or an already matching filesystem counts as success. */
nx_error nx_pid1_mount_early(nx_pid1_console *console);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_MOUNT_H */
