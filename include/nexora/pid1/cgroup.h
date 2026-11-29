/* PID 1 cgroup scope ownership.
 *
 * systemd creates a special init.scope under the manager's cgroup root, puts
 * PID 1 there, and moves the other processes still sitting in the root cgroup
 * into that scope. Nexora follows the same containment model: unmanaged
 * processes are adopted into init.scope, while Service Manager keeps its
 * per-service cgroups as siblings under the manager root. The scope is not a
 * security boundary; it is a shutdown/ownership boundary. */
#ifndef NEXORA_PID1_CGROUP_H
#define NEXORA_PID1_CGROUP_H

#include <stddef.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_PID1_CGROUP_PATH_MAX 300

/* Requires PID 1. Discover the writable unified-cgroup root, create
 * <root>/init.scope, attach PID 1, and migrate the remaining direct members
 * of <root> into the scope. root_out receives the manager root (the parent of
 * init.scope) so the Service Manager can keep per-service cgroups as
 * siblings; scope_out receives init.scope.
 *
 * Migration of an individual process is best-effort: kernel threads and
 * processes leaving the root concurrently are ignored. Missing/read-only
 * cgroup v2 returns NX_ERR_UNSUPPORTED and leaves the caller unchanged. */
nx_error nx_pid1_cgroup_scope_setup(char *root_out, size_t root_cap,
                                    char *scope_out, size_t scope_cap);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_CGROUP_H */
