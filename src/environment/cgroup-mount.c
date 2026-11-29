#include "nexora/environment/cgroup.h"

#include "nexora/environment/cgroup-bases.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

bool nx_cgroup_join_env(const char *mountpoint, const char *mount_root,
                               const char *self, char *out, size_t cap)
{
    size_t base_len = strlen(mountpoint);
    size_t root_len = strlen(mount_root);
    const char *suffix;
    int n;

    if (root_len > 1) {
        size_t self_len = strlen(self);
        if (self_len < root_len || strncmp(self, mount_root, root_len) != 0 ||
            (self[root_len] != '/' && self[root_len] != '\0')) {
            /* The mount exposes a subtree that does not contain this process
             * cgroup. Appending the full self path would fabricate a path in
             * an unrelated subtree, so reject the candidate. */
            return false;
        }
        suffix = self + root_len;
    } else if (root_len == 1 && mount_root[0] == '/') {
        suffix = self;
    } else {
        return false;
    }
    if (strcmp(self, "/") == 0) {
        suffix = "";
    }
    if (base_len > 0 && mountpoint[base_len - 1] == '/' && suffix[0] == '/') {
        suffix++;
    }
    n = snprintf(out, cap, "%s%s", mountpoint, suffix);
    return n >= 0 && (size_t)n < cap;
}

size_t nx_cgroup_discover_v2_bases(const char *root, char *out, size_t stride,
                                   size_t max)
{
    nx_cgroup_info info;
    const char *self;
    size_t found = 0;

    if (root == NULL || out == NULL || stride < 2u || max == 0) {
        return 0;
    }
    if (nx_cgroup_detect(root, &info) != NX_OK ||
        !info.mounted_v2 || !info.self_declares_v2 ||
        info.mountinfo_input_truncated || info.self_input_truncated ||
        info.self_line_truncated || info.mountinfo_truncated ||
        info.mountinfo_malformed || info.self_malformed ||
        info.self_no_final_newline || info.self_field_truncated ||
        info.controller_field_truncated || info.v1_self_overflow ||
        info.v1_mount_overflow || info.v2_mount_overflow) {
        return 0;
    }
    self = info.self_v2_path[0] != '\0' ? info.self_v2_path : "/";
    for (size_t m = 0; m < info.v2_mount_count && found < max; m++) {
        char base[NX_CGROUP_MOUNT_PATH_MAX * 2u];
        if (!nx_cgroup_join_env(info.v2_mountpoints[m], info.v2_roots[m],
                                self, base, sizeof(base))) {
            continue;
        }
        if (strlen(base) >= stride) {
            continue;
        }
        (void)snprintf(out + found * stride, stride, "%s", base);
        found++;
    }
    return found;
}

static bool nx_cgroup_unescape(const char *in, char *out, size_t cap)
{
    size_t used = 0;

    while (*in != '\0') {
        if (*in == '\\') {
            unsigned value;
            if (in[1] < '0' || in[1] > '7' || in[2] < '0' || in[2] > '7' ||
                in[3] < '0' || in[3] > '7') {
                return false;
            }
            value = (unsigned)(in[1] - '0') * 64u +
                    (unsigned)(in[2] - '0') * 8u + (unsigned)(in[3] - '0');
            if (value == 0 || value > 255u || used + 1 >= cap) {
                return false;
            }
            out[used++] = (char)value;
            in += 4;
        } else {
            if (used + 1 >= cap) {
                return false;
            }
            out[used++] = *in++;
        }
    }
    out[used] = '\0';
    return true;
}

nx_error nx_cgroup_parse_mounts(const char *text, nx_cgroup_info *info)
{
    size_t pos = 0;

    if (text == NULL || info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    while (text[pos] != '\0') {
        size_t line_end = pos;
        char line[1024];
        size_t len;
        char *tokens[64];
        size_t count = 0;
        size_t dash = SIZE_MAX;
        bool token_overflow = false;
        char *p;

        while (text[line_end] != '\0' && text[line_end] != '\n') {
            line_end++;
        }
        len = line_end - pos;
        if (len >= sizeof(line) - 1u) {
            info->mountinfo_truncated = true;
            pos = (text[line_end] == '\n') ? line_end + 1u : line_end;
            continue;
        }
        memcpy(line, text + pos, len);
        line[len] = '\0';
        if (text[line_end] == '\0') {
            /* /proc mountinfo records are newline-terminated. A missing
             * newline means the read was cut or the record is incomplete. */
            info->mountinfo_truncated = true;
            pos = line_end;
            continue;
        }
        pos = line_end + 1u;

        p = line;
        while (*p != '\0') {
            while (*p == ' ') {
                p++;
            }
            if (*p == '\0') {
                break;
            }
            if (count >= sizeof(tokens) / sizeof(tokens[0])) {
                token_overflow = true;
                break;
            }
            tokens[count++] = p;
            /* mountinfo octal escapes (\040) are part of the token, not a
             * field separator. Skip a backslash and its following octal
             * digits so an escaped field can never split into two tokens. */
            while (*p != '\0' && *p != ' ') {
                if (*p == '\\') {
                    size_t esc = 1;
                    while (esc < 4 && p[esc] != '\0') {
                        esc++;
                    }
                    p += esc;
                    continue;
                }
                p++;
            }
            if (*p == ' ') {
                *p = '\0';
                p++;
            }
        }
        if (token_overflow || count < 7) {
            info->mountinfo_malformed = true;
            continue;
        }
        for (size_t i = 0; i < count; i++) {
            if (strcmp(tokens[i], "-") == 0) {
                dash = i;
                break;
            }
        }
        if (dash == SIZE_MAX || dash + 1 >= count) {
            info->mountinfo_malformed = true;
            continue;
        }

        if (strcmp(tokens[dash + 1], "cgroup") == 0) {
            nx_cgroup_v1_entry *entry = NULL;
            info->mounted_v1 = true;
            info->v1_hierarchy_count++;
            if (info->v1_mount_stored < NX_CGROUP_MAX_V1) {
                entry = &info->v1_mount_entries[info->v1_mount_stored++];
                if (!nx_cgroup_unescape(tokens[4], entry->mountpoint,
                                        sizeof(entry->mountpoint)) ||
                    !nx_cgroup_unescape(tokens[3], entry->path,
                                        sizeof(entry->path))) {
                    info->v1_mount_stored--;
                    info->mountinfo_malformed = true;
                } else if (dash + 3 < count) {
                    const char *list = strchr(tokens[dash + 3], ',');
                    if (snprintf(entry->controllers, sizeof(entry->controllers),
                                 "%s", list != NULL ? list + 1 : "") >=
                        (int)sizeof(entry->controllers)) {
                        info->controller_field_truncated = true;
                    }
                }
            } else {
                info->v1_mount_overflow = true;
            }
        } else if (strcmp(tokens[dash + 1], "cgroup2") == 0) {
            char mountpoint[NX_CGROUP_MOUNT_PATH_MAX];
            char root[NX_CGROUP_MOUNT_PATH_MAX];

            info->mounted_v2 = true;
            if (!nx_cgroup_unescape(tokens[4], mountpoint, sizeof(mountpoint)) ||
                !nx_cgroup_unescape(tokens[3], root, sizeof(root))) {
                info->mountinfo_malformed = true;
                continue;
            }
            if (info->v2_mount_count < NX_CGROUP_MAX_MOUNTS) {
                if (snprintf(info->v2_mountpoints[info->v2_mount_count],
                             sizeof(info->v2_mountpoints[0]), "%s", mountpoint) >=
                    (int)sizeof(info->v2_mountpoints[0]) ||
                    snprintf(info->v2_roots[info->v2_mount_count],
                             sizeof(info->v2_roots[0]), "%s", root) >=
                    (int)sizeof(info->v2_roots[0])) {
                    info->mountinfo_malformed = true;
                    continue;
                }
                info->v2_mount_count++;
            } else {
                info->v2_mount_overflow = true;
            }
        }
        if (text[line_end] == '\0') {
            break;
        }
    }
    return NX_OK;
}
