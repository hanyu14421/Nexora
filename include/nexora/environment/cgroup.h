/* cgroup observation: version, mount state, controllers and scope depth. */
#ifndef NEXORA_ENVIRONMENT_CGROUP_H
#define NEXORA_ENVIRONMENT_CGROUP_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NX_CGROUP_VERSION_UNKNOWN = 0,
    NX_CGROUP_V1,
    NX_CGROUP_V2,
    NX_CGROUP_HYBRID
} nx_cgroup_version;

#define NX_CGROUP_NAME_MAX 24
#define NX_CGROUP_MAX_CONTROLLERS 12
#define NX_CGROUP_PATH_MAX 256
#define NX_CGROUP_MAX_MOUNTS 16
#define NX_CGROUP_MAX_V1 16
#define NX_CGROUP_MOUNT_PATH_MAX 256
#define NX_CGROUP_CONTROLLER_LIST_MAX 96

typedef enum {
    NX_CGROUP_CAP_UNKNOWN = 0,
    NX_CGROUP_CAP_UNSUPPORTED,
    NX_CGROUP_CAP_UNAVAILABLE,
    NX_CGROUP_CAP_ACCESSIBLE,   /* files readable; create/attach not proven */
    NX_CGROUP_CAP_AVAILABLE,    /* reserved: only after real runtime proof */
    NX_CGROUP_CAP_NOT_RUN
} nx_cgroup_capability;

typedef enum {
    NX_CGROUP_V1_MATCH_NONE = 0,
    NX_CGROUP_V1_MATCH_EXACT,
    NX_CGROUP_V1_MATCH_MOUNT_SUBSET,
    NX_CGROUP_V1_MATCH_SELF_SUBSET,
    NX_CGROUP_V1_MATCH_PARTIAL
} nx_cgroup_v1_match;

typedef struct {
    char path[NX_CGROUP_PATH_MAX];
    char mountpoint[NX_CGROUP_MOUNT_PATH_MAX];
    char controllers[NX_CGROUP_CONTROLLER_LIST_MAX];
    size_t associated_mount;
    size_t match_count;
    nx_cgroup_v1_match match;
    bool mount_associated;
} nx_cgroup_v1_entry;

typedef struct {
    nx_cgroup_version version;
    nx_status status;
    char self_path[NX_CGROUP_PATH_MAX];
    char self_v2_path[NX_CGROUP_PATH_MAX];
    size_t v1_hierarchy_count;
    size_t self_v1_lines;
    nx_cgroup_v1_entry v1_self_entries[NX_CGROUP_MAX_V1];
    size_t v1_self_stored;
    nx_cgroup_v1_entry v1_mount_entries[NX_CGROUP_MAX_V1];
    size_t v1_mount_stored;
    char v2_mountpoints[NX_CGROUP_MAX_MOUNTS][NX_CGROUP_MOUNT_PATH_MAX];
    char v2_roots[NX_CGROUP_MAX_MOUNTS][NX_CGROUP_MOUNT_PATH_MAX];
    size_t v2_mount_count;
    bool mountinfo_truncated;
    bool mountinfo_malformed;
    bool self_input_truncated;
    bool mountinfo_input_truncated;
    bool self_line_truncated;
    bool self_malformed;
    bool self_no_final_newline;
    bool self_field_truncated;
    bool controller_field_truncated;
    bool v1_self_overflow;
    bool v1_mount_overflow;
    bool v2_mount_overflow;
    char v2_selected_base[NX_CGROUP_MOUNT_PATH_MAX * 2u];
    nx_cgroup_capability v1_runtime;
    nx_cgroup_capability v2_runtime;
    bool v2_procs_visible;
    bool self_declares_v2;
    bool mounted_v1;
    bool mounted_v2;
    char controllers[NX_CGROUP_MAX_CONTROLLERS][NX_CGROUP_NAME_MAX];
    size_t controller_count;
    bool controllers_inherited; /* read from cgroup.controllers, not mount opts */
    int container_scope_depth;
    nx_evidence_list evidence;
} nx_cgroup_info;

const char *nx_cgroup_version_name(nx_cgroup_version version);
const char *nx_cgroup_capability_name(nx_cgroup_capability capability);

void nx_cgroup_info_init(nx_cgroup_info *info);

/* Parse /proc/self/cgroup. */
nx_error nx_cgroup_parse_self(const char *text, nx_cgroup_info *info);

/* Parse mountinfo text for cgroup / cgroup2 mounts. */
nx_error nx_cgroup_parse_mounts(const char *text, nx_cgroup_info *info);

/* Count runtime scopes visible in a cgroup path, e.g.
 * "/docker/<id>/docker/<id>" -> 2. */
int nx_cgroup_scope_depth(const char *path);

/* Compose mountpoint + self path when mount root is a component-wise ancestor
 * of self; shared by the v2 probe and the containment candidate builder. */
bool nx_cgroup_join_env(const char *mountpoint, const char *mount_root,
                        const char *self, char *out, size_t cap);

nx_error nx_cgroup_detect(const char *root, nx_cgroup_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_CGROUP_H */
