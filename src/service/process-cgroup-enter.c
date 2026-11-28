#define _POSIX_C_SOURCE 200809L

#include "process_internal.h"
#include "nexora/environment/cgroup.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NX_RUN_CGROUP_ROOT_MAX 384u
#define NX_RUN_CGROUP_REL_MAX 512u
#define NX_RUN_CGROUP_MEMBER_MAX 768u
#define NX_RUN_CGROUP_CHOICES 2u

typedef struct {
    char mountpoint[NX_CGROUP_MOUNT_PATH_MAX];
    char rel[NX_RUN_CGROUP_REL_MAX];
} run_choice;

static char run_cgroup_test_root[NX_RUN_CGROUP_ROOT_MAX];
static bool run_cgroup_test_root_set;

void nx_proc_set_run_in_cgroup_test_root(const char *root)
{
    run_cgroup_test_root_set = root != NULL;
    if (root != NULL) {
        (void)snprintf(run_cgroup_test_root, sizeof(run_cgroup_test_root), "%s", root);
    } else {
        run_cgroup_test_root[0] = '\0';
    }
}

static const char *run_cgroup_root(void)
{
    return run_cgroup_test_root_set ? run_cgroup_test_root : "/";
}

/* A path component cannot be empty, "." or "..". Control characters are
 * rejected so a config line cannot smuggle a second record or a terminal
 * escape into diagnostics. */
static bool run_cgroup_path_valid(const char *path)
{
    const char *p;
    bool at_start = true;

    if (path == NULL || path[0] == '\0') {
        return false;
    }
    p = path;
    if (*p == '/') {
        p++;
        if (*p == '\0') {
            return true;
        }
    }
    for (; *p != '\0'; p++) {
        if (*p == '/') {
            if (at_start) {
                return false;
            }
            at_start = true;
            continue;
        }
        if ((unsigned char)*p < 0x20u || (unsigned char)*p == 0x7fu) {
            return false;
        }
        if (at_start) {
            const char *end = p;
            size_t len;
            while (end[0] != '\0' && end[0] != '/') {
                end++;
            }
            len = (size_t)(end - p);
            if ((len == 1u && p[0] == '.') || (len == 2u && p[0] == '.' && p[1] == '.')) {
                return false;
            }
            at_start = false;
        }
    }
    return !at_start;
}

static bool run_path_under_root(const char *member, const char *root)
{
    size_t root_len = strlen(root);

    if (strcmp(root, "/") == 0) {
        return true;
    }
    return strlen(member) >= root_len && strncmp(member, root, root_len) == 0 &&
           (member[root_len] == '/' || member[root_len] == '\0');
}

/* Map a cgroup membership path to a directory relative to the selected mount.
 * mount_root is the membership path exposed at the mountpoint. A target below
 * a delegated mount root is mapped by stripping that root; a target outside it
 * is ambiguous between host and namespace paths and is rejected. */
static bool run_member_to_rel(const char *mount_root, const char *member,
                              char *rel, size_t cap)
{
    const char *suffix;

    if (!run_path_under_root(member, mount_root)) {
        return false;
    }
    if (strcmp(mount_root, "/") == 0) {
        suffix = member;
        while (*suffix == '/') {
            suffix++;
        }
    } else {
        suffix = member + strlen(mount_root);
        while (*suffix == '/') {
            suffix++;
        }
    }
    if (snprintf(rel, cap, "%s", suffix) >= (int)cap) {
        return false;
    }
    return true;
}

static bool run_append_member(const char *base, const char *path,
                              char *out, size_t cap)
{
    int n;

    if (strcmp(base, "/") == 0) {
        n = snprintf(out, cap, "/%s", path);
    } else {
        n = snprintf(out, cap, "%s/%s", base, path);
    }
    return n >= 0 && (size_t)n < cap;
}

static void run_add_choice(run_choice *chosen, size_t *count,
                           const char *mountpoint, const char *rel)
{
    size_t stored = *count < NX_RUN_CGROUP_CHOICES ? *count : NX_RUN_CGROUP_CHOICES;

    for (size_t i = 0; i < stored; i++) {
        if (strcmp(chosen[i].mountpoint, mountpoint) == 0 &&
            strcmp(chosen[i].rel, rel) == 0) {
            return;
        }
    }
    if (*count >= NX_RUN_CGROUP_CHOICES) {
        *count = NX_RUN_CGROUP_CHOICES + 1u;
        return;
    }
    (void)snprintf(chosen[*count].mountpoint, sizeof(chosen[*count].mountpoint),
                   "%s", mountpoint);
    (void)snprintf(chosen[*count].rel, sizeof(chosen[*count].rel), "%s", rel);
    (*count)++;
}

static bool run_controller_alias(const char *list, const char *component)
{
    size_t pos = 0;

    while (list[pos] != '\0') {
        size_t start;
        size_t end = pos;
        while (list[end] != '\0' && list[end] != ',') {
            end++;
        }
        start = pos;
        while (start < end && list[start] == ' ') {
            start++;
        }
        while (end > start && list[end - 1u] == ' ') {
            end--;
        }
        if (end - start == strlen(component) &&
            strncmp(list + start, component, end - start) == 0) {
            return true;
        }
        if (end - start > 5u && strncmp(list + start, "name=", 5u) == 0 &&
            end - start - 5u == strlen(component) &&
            strncmp(list + start + 5u, component, end - start - 5u) == 0) {
            return true;
        }
        if (list[end] == '\0') {
            break;
        }
        pos = end + 1u;
    }
    return false;
}

static bool run_first_component(const char *target, char *component, size_t cap)
{
    const char *slash;
    size_t len;

    if (target[0] != '/') {
        return false;
    }
    slash = strchr(target + 1, '/');
    len = slash != NULL ? (size_t)(slash - (target + 1)) : strlen(target + 1);
    if (len == 0 || len >= cap) {
        return false;
    }
    memcpy(component, target + 1, len);
    component[len] = '\0';
    return true;
}

static bool run_v1_prefix_matches(const nx_cgroup_v1_entry *mount,
                                  const char *target)
{
    char component[NX_CGROUP_CONTROLLER_LIST_MAX];
    const char *base;

    if (!run_first_component(target, component, sizeof(component))) {
        return false;
    }
    base = strrchr(mount->mountpoint, '/');
    base = base != NULL ? base + 1 : mount->mountpoint;
    return strcmp(component, mount->controllers) == 0 ||
           strcmp(component, base) == 0 ||
           run_controller_alias(mount->controllers, component);
}

static bool run_v1_membership_prefix(const nx_cgroup_info *info,
                                     const char *target)
{
    char component[NX_CGROUP_CONTROLLER_LIST_MAX];

    if (!run_first_component(target, component, sizeof(component))) {
        return false;
    }
    for (size_t i = 0; i < info->v1_self_stored; i++) {
        if (run_controller_alias(info->v1_self_entries[i].controllers, component)) {
            return true;
        }
    }
    return false;
}

static size_t run_resolve_absolute(const nx_cgroup_info *info, const char *path,
                                   run_choice *chosen)
{
    size_t count = 0;
    bool v1_recognized = run_v1_membership_prefix(info, path);

    /* In a hybrid hierarchy, a controller-prefixed absolute path names the
     * v1 mount, not an identically looking directory in the v2 subtree.
     * Resolve that namespace first. Once any v1 controller namespace matches,
     * a mount-root mismatch is a hard failure; never reinterpret it as v2. */
    for (size_t m = 0; m < info->v1_mount_stored; m++) {
        const nx_cgroup_v1_entry *mount = &info->v1_mount_entries[m];
        const char *slash;
        char rel[NX_RUN_CGROUP_REL_MAX];
        if (!run_v1_prefix_matches(mount, path)) {
            continue;
        }
        v1_recognized = true;
        slash = strchr(path + 1, '/');
        if (!run_member_to_rel(mount->path, slash != NULL ? slash : "/",
                               rel, sizeof(rel))) {
            continue;
        }
        run_add_choice(chosen, &count, mount->mountpoint, rel);
    }
    if (v1_recognized) {
        return count;
    }
    for (size_t m = 0; m < info->v2_mount_count; m++) {
        char rel[NX_RUN_CGROUP_REL_MAX];
        if (!run_member_to_rel(info->v2_roots[m], path, rel, sizeof(rel))) {
            continue;
        }
        run_add_choice(chosen, &count, info->v2_mountpoints[m], rel);
    }
    return count;
}

static size_t run_resolve_relative(const nx_cgroup_info *info, const char *path,
                                   run_choice *chosen)
{
    char member[NX_RUN_CGROUP_MEMBER_MAX];
    const char *self;
    size_t hierarchies;
    size_t count = 0;

    hierarchies = info->self_v1_lines + (info->self_declares_v2 ? 1u : 0u);
    if (hierarchies != 1u) {
        return 0;
    }
    if (info->self_declares_v2) {
        self = info->self_v2_path[0] != '\0' ? info->self_v2_path : "/";
        if (!run_append_member(self, path, member, sizeof(member))) {
            return 0;
        }
        for (size_t m = 0; m < info->v2_mount_count; m++) {
            char rel[NX_RUN_CGROUP_REL_MAX];
            if (!run_member_to_rel(info->v2_roots[m], member, rel, sizeof(rel))) {
                continue;
            }
            run_add_choice(chosen, &count, info->v2_mountpoints[m], rel);
        }
        return count;
    }
    if (info->self_v1_lines == 1u && info->v1_self_stored == 1u) {
        const nx_cgroup_v1_entry *entry = &info->v1_self_entries[0];
        const nx_cgroup_v1_entry *mount;
        char rel[NX_RUN_CGROUP_REL_MAX];

        /* A v1 relative path belongs to the one hierarchy that contains this
         * manager. Other mounts visible in the same mount namespace are not
         * alternatives: joining them would fabricate an unrelated placement. */
        if (!entry->mount_associated ||
            entry->associated_mount >= info->v1_mount_stored) {
            return 0;
        }
        mount = &info->v1_mount_entries[entry->associated_mount];
        self = entry->path;
        if (!run_append_member(self, path, member, sizeof(member)) ||
            !run_member_to_rel(mount->path, member, rel, sizeof(rel))) {
            return 0;
        }
        run_add_choice(chosen, &count, mount->mountpoint, rel);
        return count;
    }
    return 0;
}

static int run_open_mount_dir(const char *mountpoint, const char *rel)
{
    char work[NX_RUN_CGROUP_REL_MAX];
    char *save = NULL;
    char *component;
    int fd;

    fd = open(mountpoint, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return -1;
    }
    if (rel[0] == '\0') {
        return fd;
    }
    (void)snprintf(work, sizeof(work), "%s", rel);
    for (component = strtok_r(work, "/", &save); component != NULL;
         component = strtok_r(NULL, "/", &save)) {
        int next = openat(fd, component,
                          O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        int saved = errno;
        (void)close(fd);
        if (next < 0) {
            errno = saved;
            return -1;
        }
        fd = next;
    }
    return fd;
}

static nx_error run_resolve_dir(const char *path, int *out_fd)
{
    nx_cgroup_info info;
    run_choice choices[NX_RUN_CGROUP_CHOICES];
    size_t count;
    int fd;

    if (!run_cgroup_path_valid(path)) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    /* Shared discovery is the only authority for mountpoints and mount roots;
     * hardcoding /sys/fs/cgroup would mis-handle delegated and non-default
     * mounts. An incomplete discovery is an error, never a guess. */
    if (nx_cgroup_detect(run_cgroup_root(), &info) != NX_OK ||
        info.status != NX_STATUS_DETECTED) {
        return NX_ERR_IO;
    }
    memset(choices, 0, sizeof(choices));
    count = path[0] == '/' ? run_resolve_absolute(&info, path, choices)
                           : run_resolve_relative(&info, path, choices);
    if (count != 1u) {
        return count == 0 ? NX_ERR_NOT_FOUND : NX_ERR_INVALID_ARGUMENT;
    }
    fd = run_open_mount_dir(choices[0].mountpoint, choices[0].rel);
    if (fd < 0) {
        return NX_ERR_NOT_FOUND;
    }
    *out_fd = fd;
    return NX_OK;
}

static nx_error write_pid(int fd, pid_t pid)
{
    char pidbuf[32];
    size_t len;
    size_t off = 0;

    len = (size_t)snprintf(pidbuf, sizeof(pidbuf), "%ld", (long)pid);
    if (len == 0 || len >= sizeof(pidbuf)) {
        return NX_ERR_IO;
    }
    while (off < len) {
        ssize_t written = write(fd, pidbuf + off, len - off);
        if (written < 0 && errno == EINTR) {
            continue;
        }
        if (written <= 0) {
            return NX_ERR_IO;
        }
        off += (size_t)written;
    }
    return NX_OK;
}

nx_error nx_proc_enter_cgroup(const char *path)
{
    int dir_fd = -1;
    int procs_fd;
    nx_error err;

    if (path == NULL || path[0] == '\0') {
        return NX_OK;
    }
    err = run_resolve_dir(path, &dir_fd);
    if (err != NX_OK) {
        return err;
    }
    /* cgroup.procs is a regular-looking cgroup file. O_NOFOLLOW prevents a
     * substituted symlink from redirecting the PID write outside the cgroup. */
    procs_fd = openat(dir_fd, "cgroup.procs",
                      O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    (void)close(dir_fd);
    if (procs_fd < 0) {
        return NX_ERR_NOT_FOUND;
    }
    err = write_pid(procs_fd, getpid());
    (void)close(procs_fd);
    return err;
}
