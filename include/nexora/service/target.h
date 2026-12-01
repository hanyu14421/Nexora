/* Target units: dependency aggregation nodes with no process of their own.
 *
 * Supported [Unit] directives: Description, Requires, Wants, After, Before,
 * Conflicts. [Target] is accepted empty. [Install] recognizes WantedBy and
 * RequiredBy but records no enablement state; installation is out of scope.
 *
 * Targets are registered with the Service Manager as prepared
 * Kind=group/Ready=immediate nodes by nx-runtime, so starting a target starts
 * its dependency closure and a service may Requires=/After= a .target.
 */
#ifndef NEXORA_SERVICE_TARGET_H
#define NEXORA_SERVICE_TARGET_H

#include <stddef.h>

#include "nexora/common/error.h"
#include "nexora/config/unit.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_TARGET_MAX 16

nx_error nx_target_parse_file(const char *path, nx_unit *unit, nx_unit_diag *diag);
nx_error nx_target_load_dir(const char *dir, nx_unit *units, size_t cap, size_t *count,
                            nx_unit_diag *diag);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_SERVICE_TARGET_H */
