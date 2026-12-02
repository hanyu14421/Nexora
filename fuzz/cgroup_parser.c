#include "nexora/environment/cgroup.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_cgroup_info self_info;
    nx_cgroup_info mount_info;
    char *input;

    if (size > 65536u) return 0;
    input = malloc(size + 1u);
    if (input == NULL) return 0;
    if (size != 0) memcpy(input, data, size);
    input[size] = '\0';

    nx_cgroup_info_init(&self_info);
    nx_cgroup_info_init(&mount_info);
    (void)nx_cgroup_parse_self(input, &self_info);
    (void)nx_cgroup_parse_mounts(input, &mount_info);

    if (self_info.v1_self_stored > NX_CGROUP_MAX_V1 ||
        self_info.v1_mount_stored > NX_CGROUP_MAX_V1 ||
        self_info.v2_mount_count > NX_CGROUP_MAX_MOUNTS ||
        self_info.controller_count > NX_CGROUP_MAX_CONTROLLERS ||
        mount_info.v1_self_stored > NX_CGROUP_MAX_V1 ||
        mount_info.v1_mount_stored > NX_CGROUP_MAX_V1 ||
        mount_info.v2_mount_count > NX_CGROUP_MAX_MOUNTS ||
        mount_info.controller_count > NX_CGROUP_MAX_CONTROLLERS) {
        __builtin_trap();
    }
    free(input);
    return 0;
}
