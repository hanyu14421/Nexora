/* Dependency resolution and start ordering.
 *
 * Semantics implemented (explicit subset):
 *   Requires  strong dependency: missing unit is an error; failure propagates
 *   Wants     weak dependency: missing unit is ignored; failure does not
 *             propagate
 *   After     ordering only (start after the named unit, if it is in the plan)
 *   Before    ordering only (start before the named unit, if in the plan)
 *   Conflicts starting two conflicting units in one plan is an error
 *
 * Ordering is returned as parallel levels: units on the same level have no
 * ordering relation and may be started concurrently.
 */
#ifndef NEXORA_SERVICE_DEPENDENCY_H
#define NEXORA_SERVICE_DEPENDENCY_H

#include <stddef.h>

#include "nexora/common/error.h"
#include "nexora/config/unit.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t index; /* index into the unit array */
    size_t level; /* 0 = no dependencies inside the plan */
} nx_plan_entry;

typedef struct {
    nx_plan_entry entries[NX_UNIT_MAX];
    size_t count;
    size_t level_count;
} nx_start_plan;

/* Build a start plan for `target`, or for every loaded unit when target is
 * NULL. Detects missing Requires, conflicting units and dependency cycles. */
nx_error nx_dependency_plan(const nx_unit *units, size_t count, const char *target,
                            nx_start_plan *plan, nx_unit_diag *diag);

/* Same closure/topology rules, but the target is addressed by array index.
 * Used when a transient instance unit is appended after the loaded units and
 * its name may legitimately duplicate a template's name. */
nx_error nx_dependency_plan_from_index(const nx_unit *units, size_t count, size_t target,
                                       nx_start_plan *plan, nx_unit_diag *diag);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_SERVICE_DEPENDENCY_H */
