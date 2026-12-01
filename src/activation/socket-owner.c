#define _POSIX_C_SOURCE 200809L

/* Pathname ownership by inode identity: bind() records the node it created,
 * and every later chmod/unlink first proves the path still names that node. */
#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>

bool nx_socket_path_is_owned(const char *path, const nx_socket_runtime *rt)
{
    struct stat st;

    if (rt == NULL || !rt->path_identity_valid) {
        return false;
    }
    if (lstat(path, &st) != 0) {
        return false;
    }
    return st.st_dev == rt->path_dev && st.st_ino == rt->path_ino;
}

int nx_socket_chmod_owned(const char *path, mode_t mode, nx_socket_runtime *rt)
{
    if (rt->path_identity_valid && !nx_socket_path_is_owned(path, rt)) {
        errno = EBUSY;
        return -1;
    }
    return chmod(path, mode);
}

static int resolve_owner(const char *name, bool user, uid_t *uid, gid_t *gid,
                         char *err, size_t cap)
{
    char *end = NULL;
    unsigned long v;

    if (name == NULL || name[0] == '\0') {
        return 0;
    }
    if (name[0] >= '0' && name[0] <= '9') {
        v = strtoul(name, &end, 10);
        if (end == NULL || *end != '\0') {
            (void)snprintf(err, cap, "invalid numeric socket %s '%s'",
                           user ? "user" : "group", name);
            errno = EINVAL;
            return -1;
        }
        if (user) {
            *uid = (uid_t)v;
        } else {
            *gid = (gid_t)v;
        }
        return 0;
    }
    if (user) {
        struct passwd *pw = getpwnam(name);
        if (pw == NULL) {
            (void)snprintf(err, cap, "unknown socket user '%s'", name);
            errno = EINVAL;
            return -1;
        }
        *uid = pw->pw_uid;
    } else {
        struct group *gr = getgrnam(name);
        if (gr == NULL) {
            (void)snprintf(err, cap, "unknown socket group '%s'", name);
            errno = EINVAL;
            return -1;
        }
        *gid = gr->gr_gid;
    }
    return 0;
}

int nx_socket_ensure_parent_dirs(const char *path, unsigned mode, char *err, size_t cap)
{
    char copy[NX_SOCKET_ADDR_MAX];
    char *slash;
    size_t len;

    if (path == NULL || path[0] != '/') {
        return 0;
    }
    if (mode == 0) {
        mode = 0755;
    }
    len = strlen(path);
    if (len >= sizeof(copy)) {
        (void)snprintf(err, cap, "socket path too long: %s", path);
        return -1;
    }
    (void)snprintf(copy, sizeof(copy), "%s", path);
    slash = strrchr(copy, '/');
    if (slash == NULL || slash == copy) {
        return 0;
    }
    *slash = '\0';
    for (char *p = copy + 1; ; p++) {
        if (*p == '/' || *p == '\0') {
            char saved = *p;
            int rc;

            *p = '\0';
            rc = mkdir(copy, (mode_t)mode);
            if (rc != 0 && errno != EEXIST) {
                (void)snprintf(err, cap, "cannot create socket directory %s: %s", copy,
                               strerror(errno));
                return -1;
            }
            if (rc == 0) {
                (void)chmod(copy, (mode_t)mode);
            }
            *p = saved;
            if (saved == '\0') {
                break;
            }
        }
    }
    return 0;
}

int nx_socket_chown_owned(const char *path, const nx_socket_unit *unit,
                          nx_socket_runtime *rt, char *err, size_t cap)
{
    uid_t uid = getuid();
    gid_t gid = getgid();

    if (rt->path_identity_valid && !nx_socket_path_is_owned(path, rt)) {
        errno = EBUSY;
        (void)snprintf(err, cap, "socket path %s was replaced", path);
        return -1;
    }
    if (resolve_owner(unit->socket_user, true, &uid, &gid, err, cap) != 0 ||
        resolve_owner(unit->socket_group, false, &uid, &gid, err, cap) != 0) {
        return -1;
    }
    if (unit->socket_user[0] == '\0' && unit->socket_group[0] == '\0') {
        return 0;
    }
    if (chown(path, uid, gid) != 0) {
        (void)snprintf(err, cap, "chown socket path %s: %s", path, strerror(errno));
        return -1;
    }
    return 0;
}

int nx_socket_unlink_owned(const char *path, nx_socket_runtime *rt)
{
    if (rt->path_identity_valid && !nx_socket_path_is_owned(path, rt)) {
        /* Someone replaced the node: release our claim, touch nothing. */
        rt->owns_path = false;
        rt->path_identity_valid = false;
        return 0;
    }
    if (unlink(path) != 0 && errno != ENOENT) {
        return -1;
    }
    rt->owns_path = false;
    rt->path_identity_valid = false;
    return 0;
}

