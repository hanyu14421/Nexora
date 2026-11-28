#define _POSIX_C_SOURCE 200809L

/* Pathname ownership by inode identity: bind() records the node it created,
 * and every later chmod/unlink first proves the path still names that node. */
#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <errno.h>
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

