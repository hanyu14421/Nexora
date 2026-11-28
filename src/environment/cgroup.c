#include "nexora/environment/cgroup.h"
#include "nexora/environment/cgroup-bases.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nexora/common/io.h"

void nx_cgroup_info_init(nx_cgroup_info *info)
{
    if (info == NULL) {
        return;
    }
    memset(info, 0, sizeof(*info));
    nx_evidence_init(&info->evidence);
}

const char *nx_cgroup_version_name(nx_cgroup_version version)
{
    switch (version) {
    case NX_CGROUP_V1:
        return "v1";
    case NX_CGROUP_V2:
        return "v2";
    case NX_CGROUP_HYBRID:
        return "hybrid";
    case NX_CGROUP_VERSION_UNKNOWN:
    default:
        return "unknown";
    }
}

const char *nx_cgroup_capability_name(nx_cgroup_capability capability)
{
    switch (capability) {
    case NX_CGROUP_CAP_UNSUPPORTED: return "unsupported";
    case NX_CGROUP_CAP_UNAVAILABLE: return "unavailable";
    case NX_CGROUP_CAP_ACCESSIBLE: return "accessible";
    case NX_CGROUP_CAP_AVAILABLE: return "available";
    case NX_CGROUP_CAP_NOT_RUN: return "not-run";
    case NX_CGROUP_CAP_UNKNOWN:
    default: return "unknown";
    }
}

static bool nx_controller_known(const nx_cgroup_info *info, const char *name)
{
    for (size_t i = 0; i < info->controller_count; i++) {
        if (strcmp(info->controllers[i], name) == 0) {
            return true;
        }
    }
    return false;
}

static void nx_add_controllers(nx_cgroup_info *info, const char *list)
{
    const char *p = list;

    while (*p != '\0') {
        const char *start = p;
        size_t len;
        while (*p != ',' && *p != '\0') {
            p++;
        }
        len = (size_t)(p - start);
        if (len > 0 && len < NX_CGROUP_NAME_MAX && !nx_controller_known(info, start)) {
            if (info->controller_count < NX_CGROUP_MAX_CONTROLLERS) {
                memcpy(info->controllers[info->controller_count], start, len);
                info->controllers[info->controller_count][len] = '\0';
                info->controller_count++;
            }
        }
        if (*p == ',') {
            p++;
        }
    }
}

int nx_cgroup_scope_depth(const char *path)
{
    const char *p;
    int depth = 0;

    if (path == NULL || path[0] == '\0' || strcmp(path, "/") == 0) {
        return 0;
    }
    const char *prefixes[][2] = {
        {"docker-", "docker"},
        {"libpod-", "libpod"},
        {"containerd-", "containerd"},
        {"crio-", "crio"},
        {"cri-containerd-", "cri-containerd"},
        {"lxc.", "lxc"},
        {"nspawn-", "nspawn"},
        {"", "kubepods"},
        {"", "kubepods-burstable"},
        {"", "kubepods-besteffort"},
        {"", "kubepods-guaranteed"},
    };

    p = path;
    while (*p != '\0') {
        if (*p == '/') {
            p++;
            continue;
        }
        bool matched = false;
        for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
            size_t plen = strlen(prefixes[i][0]);
            if (plen > 0 && strncmp(p, prefixes[i][0], plen) == 0) {
                depth++;
                matched = true;
                break;
            }
            size_t exact = strlen(prefixes[i][1]);
            if (strncmp(p, prefixes[i][1], exact) == 0 &&
                (p[exact] == '\0' || p[exact] == '/' || p[exact] == '.' ||
                 (exact > 8 && p[exact] == '-' && strncmp(prefixes[i][1], "kubepods", 8) == 0))) {
                depth++;
                matched = true;
                break;
            }
        }
        (void)matched;
        while (*p != '\0' && *p != '/') {
            p++;
        }
    }
    return depth;
}

nx_error nx_cgroup_parse_self(const char *text, nx_cgroup_info *info)
{
    size_t pos = 0;

    if (text == NULL || info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    while (text[pos] != '\0') {
        size_t line_end = pos;
        char line[512];
        size_t len;
        char *first;
        char *second;
        char *path;

        while (text[line_end] != '\0' && text[line_end] != '\n') {
            line_end++;
        }
        len = line_end - pos;
        if (len >= sizeof(line)) {
            info->self_line_truncated = true;
            pos = (text[line_end] == '\n') ? line_end + 1u : line_end;
            if (text[line_end] == '\0') {
                break;
            }
            continue;
        }
        memcpy(line, text + pos, len);
        line[len] = '\0';
        if (text[line_end] == '\0') {
            info->self_no_final_newline = true;
        }
        pos = (text[line_end] == '\n') ? line_end + 1u : line_end;

        first = strchr(line, ':');
        if (first == NULL) {
            info->self_malformed = true;
            continue;
        }
        second = strchr(first + 1, ':');
        if (second == NULL) {
            info->self_malformed = true;
            continue;
        }
        path = second + 1;
        *first = '\0';
        *second = '\0';
        if (path[0] == '\0') {
            info->self_malformed = true;
            continue;
        }
        if (first[1] == '\0') {
            /* "0::/path" is the unified (v2) form. */
            info->self_declares_v2 = true;
            if (snprintf(info->self_v2_path, sizeof(info->self_v2_path), "%s", path) >=
                (int)sizeof(info->self_v2_path)) {
                info->self_field_truncated = true;
            }
        } else {
            nx_cgroup_v1_entry *entry = NULL;
            if (info->v1_self_stored < NX_CGROUP_MAX_V1) {
                int n;
                entry = &info->v1_self_entries[info->v1_self_stored++];
                n = snprintf(entry->path, sizeof(entry->path), "%s", path);
                if (n < 0 || (size_t)n >= sizeof(entry->path)) {
                    info->self_field_truncated = true;
                }
                n = snprintf(entry->controllers, sizeof(entry->controllers),
                             "%s", first + 1);
                if (n < 0 || (size_t)n >= sizeof(entry->controllers)) {
                    info->controller_field_truncated = true;
                }
            } else {
                info->v1_self_overflow = true;
            }
            info->self_v1_lines++;
            nx_add_controllers(info, first + 1);
        }
        if (info->self_path[0] == '\0') {
            if (snprintf(info->self_path, sizeof(info->self_path), "%s", path) >=
                (int)sizeof(info->self_path)) {
                info->self_field_truncated = true;
            }
        }
        if (text[line_end] == '\0') {
            break;
        }
    }
    if (info->self_path[0] == '\0' && info->self_v1_lines == 0 && !info->self_declares_v2) {
        return NX_ERR_PARSE;
    }
    return NX_OK;
}

static bool nx_controller_in_list(const char *list, const char *name)
{
    const char *p = list;
    size_t name_len = strlen(name);

    while (*p != '\0') {
        const char *start = p;
        while (*p != ',' && *p != '\0') {
            p++;
        }
        if ((size_t)(p - start) == name_len && strncmp(start, name, name_len) == 0) {
            return true;
        }
        if (*p == ',') {
            p++;
        }
    }
    return false;
}

static bool nx_controller_sets_overlap(const char *a, const char *b)
{
    const char *p = a;

    while (*p != '\0') {
        char name[NX_CGROUP_NAME_MAX];
        const char *start = p;
        size_t len;
        while (*p != ',' && *p != '\0') {
            p++;
        }
        len = (size_t)(p - start);
        if (len > 0 && len < sizeof(name)) {
            memcpy(name, start, len);
            name[len] = '\0';
            if (nx_controller_in_list(b, name)) {
                return true;
            }
        }
        if (*p == ',') {
            p++;
        }
    }
    return false;
}

static bool nx_path_under_root(const char *path, const char *root)
{
    size_t root_len = strlen(root);

    if (strcmp(root, "/") == 0) {
        return true;
    }
    return strlen(path) >= root_len && strncmp(path, root, root_len) == 0 &&
           (path[root_len] == '/' || path[root_len] == '\0');
}

static bool nx_controller_list_subset(const char *subset, const char *superset)
{
    size_t pos = 0;

    while (subset[pos] != '\0') {
        size_t end = pos;
        size_t start;
        char token[NX_CGROUP_CONTROLLER_LIST_MAX];
        size_t len;

        while (subset[end] != '\0' && subset[end] != ',') {
            end++;
        }
        start = pos;
        while (start < end && subset[start] == ' ') {
            start++;
        }
        len = end - start;
        while (len > 0 && subset[start + len - 1u] == ' ') {
            len--;
        }
        if (len > 0) {
            if (len >= sizeof(token)) {
                return false;
            }
            memcpy(token, subset + start, len);
            token[len] = '\0';
            if (!nx_controller_in_list(superset, token)) {
                return false;
            }
        }
        pos = (subset[end] == ',') ? end + 1u : end;
    }
    return true;
}

static nx_cgroup_v1_match nx_cgroup_relation(const char *self, const char *mount)
{
    bool self_in_mount;
    bool mount_in_self;

    if (self[0] == '\0' || mount[0] == '\0') {
        return NX_CGROUP_V1_MATCH_NONE;
    }
    self_in_mount = nx_controller_list_subset(self, mount);
    mount_in_self = nx_controller_list_subset(mount, self);
    if (self_in_mount && mount_in_self) {
        return NX_CGROUP_V1_MATCH_EXACT;
    }
    if (mount_in_self) {
        return NX_CGROUP_V1_MATCH_MOUNT_SUBSET;
    }
    if (self_in_mount) {
        return NX_CGROUP_V1_MATCH_SELF_SUBSET;
    }
    if (nx_controller_sets_overlap(self, mount)) {
        return NX_CGROUP_V1_MATCH_PARTIAL;
    }
    return NX_CGROUP_V1_MATCH_NONE;
}

static int nx_cgroup_match_rank(nx_cgroup_v1_match match)
{
    switch (match) {
    case NX_CGROUP_V1_MATCH_EXACT:
        return 4;
    case NX_CGROUP_V1_MATCH_SELF_SUBSET:
        return 3;
    case NX_CGROUP_V1_MATCH_MOUNT_SUBSET:
        return 2;
    case NX_CGROUP_V1_MATCH_PARTIAL:
        return 1;
    case NX_CGROUP_V1_MATCH_NONE:
    default:
        return 0;
    }
}

static void nx_cgroup_associate_v1(nx_cgroup_info *info)
{
    for (size_t i = 0; i < info->v1_self_stored; i++) {
        nx_cgroup_v1_entry *self = &info->v1_self_entries[i];
        self->mount_associated = false;
        self->match = NX_CGROUP_V1_MATCH_NONE;
        self->match_count = 0;
        self->associated_mount = 0;
        for (size_t m = 0; m < info->v1_mount_stored; m++) {
            nx_cgroup_v1_entry *mount = &info->v1_mount_entries[m];
            nx_cgroup_v1_match match;
            if (!nx_path_under_root(self->path, mount->path)) {
                continue;
            }
            match = nx_cgroup_relation(self->controllers, mount->controllers);
            if (match == NX_CGROUP_V1_MATCH_NONE) {
                continue;
            }
            if (!self->mount_associated ||
                nx_cgroup_match_rank(match) > nx_cgroup_match_rank(self->match)) {
                self->associated_mount = m;
                self->match = match;
                self->mount_associated = true;
            }
            self->match_count++;
        }
    }
}

static void nx_cgroup_resolve_version(nx_cgroup_info *info)
{
    if (info->mounted_v1 && info->mounted_v2) {
        info->version = NX_CGROUP_HYBRID;
        info->status = NX_STATUS_DETECTED;
    } else if (info->mounted_v2) {
        info->version = NX_CGROUP_V2;
        info->status = NX_STATUS_DETECTED;
    } else if (info->mounted_v1) {
        info->version = NX_CGROUP_V1;
        info->status = NX_STATUS_DETECTED;
    } else if (info->self_declares_v2) {
        info->version = NX_CGROUP_V2;
        info->status = NX_STATUS_DETECTED;
    } else if (info->self_v1_lines > 0) {
        info->version = NX_CGROUP_V1;
        info->status = NX_STATUS_DETECTED;
    } else if (info->version == NX_CGROUP_VERSION_UNKNOWN) {
        info->status = NX_STATUS_UNKNOWN;
    }
}

nx_error nx_cgroup_detect(const char *root, nx_cgroup_info *info)
{
    char self_text[4096];
    char mountinfo[16384];
    char controllers[512];
    size_t len = 0;
    nx_error self_err;
    nx_error mount_err;
    bool cut = false;
    bool incomplete;

    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_cgroup_info_init(info);

    self_err = nx_io_read_file_ex(root, "/proc/self/cgroup", self_text, sizeof(self_text),
                                  &len, &cut);
    if (self_err == NX_OK && cut) {
        info->self_input_truncated = true;
        (void)nx_evidence_add(&info->evidence, "proc/self/cgroup", NX_STATUS_ERROR,
                              NX_CONFIDENCE_LOW, "input exceeds %zu-byte buffer",
                              sizeof(self_text));
    } else if (self_err == NX_OK) {
        if (nx_cgroup_parse_self(self_text, info) != NX_OK) {
            info->self_malformed = true;
            (void)nx_evidence_add(&info->evidence, "proc/self/cgroup", NX_STATUS_ERROR,
                                  NX_CONFIDENCE_LOW, "unparseable cgroup file");
        } else {
            (void)nx_evidence_add(&info->evidence, "proc/self/cgroup", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_HIGH, "path=%s", info->self_path);
        }
    } else {
        (void)nx_evidence_add(&info->evidence, "proc/self/cgroup",
                              nx_status_from_error(self_err), NX_CONFIDENCE_LOW,
                              "%s", nx_error_name(self_err));
    }

    mount_err = nx_io_read_file_ex(root, "/proc/self/mountinfo", mountinfo, sizeof(mountinfo),
                                   &len, &cut);
    if (mount_err == NX_OK && cut) {
        info->mountinfo_input_truncated = true;
        (void)nx_evidence_add(&info->evidence, "proc/self/mountinfo", NX_STATUS_ERROR,
                              NX_CONFIDENCE_LOW, "input exceeds %zu-byte buffer",
                              sizeof(mountinfo));
    } else if (mount_err == NX_OK) {
        (void)nx_cgroup_parse_mounts(mountinfo, info);
        nx_cgroup_associate_v1(info);
        (void)nx_evidence_add(&info->evidence, "proc/self/mountinfo", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "cgroup mounts v1=%s v2=%s",
                              info->mounted_v1 ? "yes" : "no",
                              info->mounted_v2 ? "yes" : "no");
    } else {
        (void)nx_evidence_add(&info->evidence, "proc/self/mountinfo",
                              nx_status_from_error(mount_err), NX_CONFIDENCE_LOW,
                              "%s", nx_error_name(mount_err));
    }

    nx_cgroup_resolve_version(info);
    incomplete = info->self_input_truncated || info->mountinfo_input_truncated ||
                 info->self_line_truncated || info->self_malformed ||
                 info->self_no_final_newline || info->self_field_truncated ||
                 info->controller_field_truncated || info->mountinfo_truncated ||
                 info->mountinfo_malformed || info->v1_self_overflow ||
                 info->v1_mount_overflow || info->v2_mount_overflow;
    if (incomplete) {
        info->status = NX_STATUS_ERROR;
    }
    info->v1_runtime = NX_CGROUP_CAP_UNSUPPORTED;
    if (incomplete) {
        (void)nx_evidence_add(&info->evidence, "cgroup/incomplete", NX_STATUS_ERROR,
                              NX_CONFIDENCE_LOW,
                              "cgroup discovery incomplete; capability not probed");
    }

    for (size_t m = 0; !incomplete && info->self_declares_v2 &&
                       m < info->v2_mount_count; m++) {
        char base[NX_CGROUP_MOUNT_PATH_MAX * 2u];
        char probe[NX_CGROUP_MOUNT_PATH_MAX * 2u + 32u];
        char scratch[16384];
        const char *self = info->self_v2_path[0] != '\0' ?
                           info->self_v2_path : "/";
        if (!nx_cgroup_join_env(info->v2_mountpoints[m], info->v2_roots[m],
                                self, base, sizeof(base))) {
            continue;
        }
        if (snprintf(probe, sizeof(probe), "%s/cgroup.controllers", base) >=
            (int)sizeof(probe)) {
            continue;
        }
        if (nx_io_read_file_ex(root, probe, controllers, sizeof(controllers), &len, &cut) !=
            NX_OK || cut) {
            continue;
        }
        {
            char trimmed[512];
            size_t i = 0;
            while (i < len && controllers[i] != '\n' && i + 1u < sizeof(trimmed)) {
                trimmed[i] = controllers[i];
                i++;
            }
            trimmed[i] = '\0';
            for (size_t c = 0; c < i; c++) {
                if (trimmed[c] == ' ') {
                    trimmed[c] = ',';
                }
            }
            if (snprintf(probe, sizeof(probe), "%s/cgroup.procs", base) >=
                (int)sizeof(probe)) {
                continue;
            }
            if (nx_io_read_file_ex(root, probe, scratch, sizeof(scratch), &len, &cut) !=
                NX_OK) {
                /* Controllers-readable but procs-unreadable is not a usable
                 * candidate; a later mount may still provide both files. */
                continue;
            }
            nx_add_controllers(info, trimmed);
            info->controllers_inherited = true;
            info->v2_procs_visible = true;
            (void)snprintf(info->v2_selected_base, sizeof(info->v2_selected_base),
                           "%s", base);
            (void)nx_evidence_add(&info->evidence, "cgroup.controllers",
                                  NX_STATUS_DETECTED, NX_CONFIDENCE_HIGH,
                                  "mount=%s controllers=%s", base, trimmed);
        }
        break;
    }
    if (info->controllers_inherited && info->v2_procs_visible) {
        info->v2_runtime = NX_CGROUP_CAP_ACCESSIBLE;
    } else if (info->mounted_v2 || info->self_declares_v2) {
        info->v2_runtime = NX_CGROUP_CAP_UNAVAILABLE;
    } else {
        info->v2_runtime = NX_CGROUP_CAP_UNKNOWN;
    }

    info->container_scope_depth = nx_cgroup_scope_depth(info->self_path);
    if (info->self_v2_path[0] != '\0') {
        int depth = nx_cgroup_scope_depth(info->self_v2_path);
        if (depth > info->container_scope_depth) {
            info->container_scope_depth = depth;
        }
    }
    for (size_t i = 0; i < info->v1_self_stored; i++) {
        int depth = nx_cgroup_scope_depth(info->v1_self_entries[i].path);
        if (depth > info->container_scope_depth) {
            info->container_scope_depth = depth;
        }
    }
    if (info->container_scope_depth > 0) {
        (void)nx_evidence_add(&info->evidence, "cgroup/scope", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM, "visible runtime scopes=%d",
                              info->container_scope_depth);
    }
    if (info->status == NX_STATUS_UNKNOWN && info->self_path[0] == '\0') {
        (void)nx_evidence_add(&info->evidence, "cgroup/summary", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE, "no cgroup layout evidence available");
    }
    return NX_OK;
}
