#include "nexora/environment/mountinfo.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define NX_MI_LINE_MAX 4096
#define NX_MI_TOKENS 16

void nx_mountinfo_info_init(nx_mountinfo_info *info)
{
    if (info == NULL) {
        return;
    }
    memset(info, 0, sizeof(*info));
}

static size_t nx_split_tokens(char *line, char *tokens[], size_t max)
{
    size_t count = 0;
    char *p = line;

    while (*p != '\0' && count < max) {
        while (*p == ' ' || *p == '\t' || *p == '\n') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        tokens[count++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n') {
            p++;
        }
        if (*p != '\0') {
            *p = '\0';
            p++;
        }
    }
    return count;
}

/* mountinfo escapes octal bytes (\040, \134, \143, ...). Decode before
 * comparing paths so an escaped runtime name is matched by its real value. */
static bool nx_mi_unescape(const char *in, char *out, size_t cap)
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

static bool nx_has_marker(const char *text, const char *needle)
{
    return text != NULL && strstr(text, needle) != NULL;
}

static void nx_handle_line(char *line, nx_mountinfo_info *info)
{
    char *tokens[NX_MI_TOKENS];
    char raw[NX_MI_LINE_MAX];
    size_t count;
    size_t dash = 0;
    bool has_dash = false;
    const char *fstype;
    char mount_point[512];
    char source[512];

    (void)snprintf(raw, sizeof(raw), "%s", line);
    count = nx_split_tokens(line, tokens, NX_MI_TOKENS);
    if (count < 7) {
        return;
    }
    for (size_t i = 0; i < count; i++) {
        if (strcmp(tokens[i], "-") == 0) {
            dash = i;
            has_dash = true;
            break;
        }
    }
    if (!has_dash || dash + 2 >= count) {
        return;
    }
    fstype = tokens[dash + 1];
    if (!nx_mi_unescape(tokens[4], mount_point, sizeof(mount_point)) ||
        !nx_mi_unescape(tokens[dash + 2], source, sizeof(source))) {
        return;
    }
    info->entry_count++;

    if (strcmp(mount_point, "/") == 0) {
        info->root_mounted = true;
        (void)snprintf(info->root_fstype, sizeof(info->root_fstype), "%s", fstype);
        (void)snprintf(info->root_source, sizeof(info->root_source), "%.63s", source);
        if (strcmp(fstype, "overlay") == 0) {
            info->root_overlay = true;
        }
        if (strcmp(fstype, "virtiofs") == 0 || strcmp(fstype, "9p") == 0) {
            info->root_virtiofs = true;
        }
    }
    if (strcmp(fstype, "cgroup") == 0) {
        info->cgroup_v1_mounted = true;
    }
    if (strcmp(fstype, "cgroup2") == 0) {
        info->cgroup_v2_mounted = true;
    }
    if (strcmp(fstype, "overlay") == 0) {
        if (nx_has_marker(raw, "lowerdir=/var/lib/docker") ||
            nx_has_marker(raw, "lowerdir=/var/lib/containers") ||
            nx_has_marker(raw, "lowerdir=/var/lib/containerd") ||
            nx_has_marker(raw, "lowerdir=/run/kata-containers")) {
            info->overlay_over_container_storage = true;
        }
    }
    if (nx_has_marker(mount_point, "/docker") || nx_has_marker(mount_point, "/containerd") ||
        nx_has_marker(mount_point, "/libpod") || nx_has_marker(mount_point, "/kata-containers") ||
        nx_has_marker(source, "docker") || nx_has_marker(source, "kata")) {
        info->container_storage_paths = true;
    }
}

nx_error nx_mountinfo_parse(const char *text, nx_mountinfo_info *info)
{
    size_t pos = 0;

    if (text == NULL || info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    while (text[pos] != '\0') {
        char line[NX_MI_LINE_MAX];
        size_t line_len = 0;
        bool truncated = false;

        while (text[pos] != '\0' && text[pos] != '\n') {
            if (line_len + 1u < sizeof(line)) {
                line[line_len++] = text[pos];
            } else {
                truncated = true;
            }
            pos++;
        }
        line[line_len] = '\0';
        if (line_len > 0 && !truncated) {
            nx_handle_line(line, info);
        }
        if (text[pos] == '\n') {
            pos++;
        }
    }
    return NX_OK;
}
