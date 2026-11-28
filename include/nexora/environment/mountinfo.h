/* Parser for /proc/self/mountinfo and /proc/1/mountinfo.
 *
 * Only mount topology facts that are relevant to container detection are
 * extracted; the full mount table is intentionally not modelled. */
#ifndef NEXORA_ENVIRONMENT_MOUNTINFO_H
#define NEXORA_ENVIRONMENT_MOUNTINFO_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t entry_count;
    bool root_mounted;
    bool root_overlay;
    bool root_virtiofs; /* virtiofs / 9p root: sandbox style virtualized root */
    char root_fstype[32];
    char root_source[64];
    bool cgroup_v1_mounted;
    bool cgroup_v2_mounted;
    bool overlay_over_container_storage; /* overlay lowerdir under docker/containerd/kata */
    bool container_storage_paths;        /* any mount path exposing runtime storage */
} nx_mountinfo_info;

void nx_mountinfo_info_init(nx_mountinfo_info *info);
nx_error nx_mountinfo_parse(const char *text, nx_mountinfo_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_MOUNTINFO_H */
