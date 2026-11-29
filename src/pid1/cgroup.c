#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/cgroup.h"

#include "nexora/environment/cgroup-bases.h"
#include "nexora/environment/cgroup.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NX_PID1_SCOPE_NAME "init.scope"

static bool path_join(char *out, size_t cap, const char *base, const char *suffix)
{
    size_t base_len = strlen(base);
    size_t suffix_len = strlen(suffix);
    size_t need = base_len + suffix_len + 2u;

    if (need > cap) {
        return false;
    }
    if (suffix_len == 0) {
        memcpy(out, base, base_len + 1u);
    } else if (base_len > 0 && base[base_len - 1] == '/') {
        memcpy(out, base, base_len);
        memcpy(out + base_len, suffix, suffix_len + 1u);
    } else {
        memcpy(out, base, base_len);
        out[base_len] = '/';
        memcpy(out + base_len + 1u, suffix, suffix_len + 1u);
    }
    return true;
}

static bool trim_init_scope(char *path)
{
    const char *suffix = "/" NX_PID1_SCOPE_NAME;
    size_t len = strlen(path);
    size_t suffix_len = strlen(suffix);

    if (len < suffix_len || strcmp(path + len - suffix_len, suffix) != 0) {
        return false;
    }
    path[len - suffix_len] = '\0';
    return true;
}

static bool write_pid(const char *file, pid_t pid)
{
    char text[32];
    size_t len;
    ssize_t written;
    int fd;

    fd = open(file, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    len = (size_t)snprintf(text, sizeof(text), "%ld", (long)pid);
    do {
        written = write(fd, text, len);
    } while (written < 0 && errno == EINTR);
    (void)close(fd);
    return written == (ssize_t)len;
}

static bool attach_self(const char *scope)
{
    char procs[NX_PID1_CGROUP_PATH_MAX + 16];

    return path_join(procs, sizeof(procs), scope, "cgroup.procs") &&
           write_pid(procs, getpid());
}

/* Move direct root members into init.scope. Descendants of a member stay in
 * their own cgroup; they are not silently pulled into the scope. This matches
 * systemd's cg_migrate(root, scope): only processes currently in the root
 * cgroup are adopted. */
static void migrate_root_members(const char *root, const char *scope)
{
    char root_procs[NX_PID1_CGROUP_PATH_MAX + 16];
    char scope_procs[NX_PID1_CGROUP_PATH_MAX + 16];
    FILE *f;
    char line[64];

    if (!path_join(root_procs, sizeof(root_procs), root, "cgroup.procs") ||
        !path_join(scope_procs, sizeof(scope_procs), scope, "cgroup.procs")) {
        return;
    }
    f = fopen(root_procs, "r");
    if (f == NULL) {
        return;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        long pid = 0;
        char *end = NULL;

        errno = 0;
        pid = strtol(line, &end, 10);
        if (errno != 0 || end == line || pid <= 0 || pid == (long)getpid()) {
            continue;
        }
        (void)write_pid(scope_procs, (pid_t)pid);
    }
    (void)fclose(f);
}

static bool scope_candidate(const char *base, char *root, char *scope,
                            size_t root_cap)
{
    char probe[NX_PID1_CGROUP_PATH_MAX + 16];

    if (!path_join(root, root_cap, base, "")) {
        return false;
    }
    (void)trim_init_scope(root);
    while (strlen(root) > 1 && root[strlen(root) - 1] == '/') {
        root[strlen(root) - 1] = '\0';
    }
    if (root[0] == '\0') {
        return false;
    }
    if (!path_join(probe, sizeof(probe), root, "cgroup.procs") ||
        access(probe, F_OK) != 0) {
        return false;
    }
    if (!path_join(scope, NX_PID1_CGROUP_PATH_MAX, root, NX_PID1_SCOPE_NAME)) {
        return false;
    }
    return true;
}

nx_error nx_pid1_cgroup_scope_setup(char *root_out, size_t root_cap,
                                    char *scope_out, size_t scope_cap)
{
    char bases[NX_CGROUP_MAX_MOUNTS][NX_CGROUP_BASE_STRIDE];
    size_t count;
    bool attached = false;

    if (getpid() != 1) {
        return NX_ERR_UNSUPPORTED;
    }
    if (root_out == NULL || scope_out == NULL || root_cap == 0 || scope_cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    count = nx_cgroup_discover_v2_bases("/", (char *)bases,
                                        sizeof(bases[0]), NX_CGROUP_MAX_MOUNTS);
    if (count == 0) {
        return NX_ERR_UNSUPPORTED;
    }
    for (size_t i = 0; i < count; i++) {
        char root[NX_PID1_CGROUP_PATH_MAX];
        char scope[NX_PID1_CGROUP_PATH_MAX];

        if (!scope_candidate(bases[i], root, scope, sizeof(root))) {
            continue;
        }
        if (mkdir(scope, 0755) != 0 && errno != EEXIST) {
            continue;
        }
        if (!attach_self(scope)) {
            continue;
        }
        attached = true;
        migrate_root_members(root, scope);
        (void)snprintf(root_out, root_cap, "%s", root);
        (void)snprintf(scope_out, scope_cap, "%s", scope);
        break;
    }
    return attached ? NX_OK : NX_ERR_UNSUPPORTED;
}
