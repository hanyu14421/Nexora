#define _POSIX_C_SOURCE 200809L

/* FD Holder pathname ownership: bind(), identity capture and stale-socket
 * cleanup. The socket node created by this process is identified by dev/ino;
 * a pathname replaced by another process is never chmod'ed or unlinked. */
#include "fdholder-internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static void owner_error(nx_fdholder *holder, const char *text)
{
    if (holder != NULL) {
        (void)snprintf(holder->last_error, sizeof(holder->last_error), "%s", text);
    }
}

static int socket_is_live(const char *path)
{
    struct sockaddr_un addr;
    int fd;
    int live;

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        live = 1;
    } else if (errno == ECONNREFUSED || errno == ENOENT) {
        live = 0;
    } else {
        live = -1;
    }
    close(fd);
    return live;
}

static bool same_node(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && S_ISSOCK(a->st_mode);
}

/* Remove a stale socket only if the pathname still refers to the exact inode
 * that was probed as dead; a concurrent creator wins and is never unlinked. */
static int unlink_stale_socket(const char *path, const struct stat *probed)
{
    struct stat now;

    if (lstat(path, &now) != 0 || !same_node(probed, &now) || socket_is_live(path) != 0) {
        return 0; /* replaced or revived: not ours to remove */
    }
    return unlink(path) == 0 ? 1 : 0;
}

static bool holder_path_is_owned(const nx_fdholder *holder)
{
    struct stat st;

    if (!holder->path_identity_valid || holder->path[0] == '\0') {
        return false;
    }
    if (lstat(holder->path, &st) != 0 || !S_ISSOCK(st.st_mode)) {
        return false;
    }
    return st.st_dev == holder->path_dev && st.st_ino == holder->path_ino;
}

nx_error nx_fdholder_open_rules(nx_fdholder *holder, const char *path, const char *rules)
{
    struct sockaddr_un addr;
    struct stat st;
    int fd;

    if (holder == NULL || path == NULL || strlen(path) >= sizeof(addr.sun_path)) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (rules != NULL) {
        if (strlen(rules) >= NX_FDHOLDER_PATH_MAX || stat(rules, &st) != 0 ||
            (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (S_ISREG(st.st_mode) && nx_fdh_rules_check(rules) != 0) {
            owner_error(holder, "cannot read CDB rules file");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    nx_fdholder_init(holder);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        owner_error(holder, "cannot create fdholder socket");
        return NX_ERR_IO;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (lstat(path, &st) == 0) {
        int live;
        if (!S_ISSOCK(st.st_mode)) {
            close(fd);
            owner_error(holder, "fdholder path exists and is not a socket");
            return NX_ERR_CONFLICT;
        }
        live = socket_is_live(path);
        if (live != 0) {
            close(fd);
            owner_error(holder, live > 0 ? "fdholder socket is already active"
                                       : "cannot probe existing fdholder socket");
            return NX_ERR_CONFLICT;
        }
        (void)unlink_stale_socket(path, &st);
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        /* Lost the race to another creator after the stale probe. Re-probe and
         * retry at most once, only when the winner is a dead socket. */
        struct stat raced;
        if (errno == EADDRINUSE && lstat(path, &raced) == 0 && S_ISSOCK(raced.st_mode) &&
            socket_is_live(path) == 0 && unlink_stale_socket(path, &raced) == 1 &&
            bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            /* retried successfully */
        } else {
            close(fd);
            owner_error(holder, "cannot bind fdholder socket");
            return NX_ERR_IO;
        }
    }
    if (lstat(path, &st) != 0 || !S_ISSOCK(st.st_mode)) {
        close(fd);
        owner_error(holder, "fdholder socket identity is unreadable after bind");
        return NX_ERR_IO;
    }
    holder->path_identity_valid = true;
    holder->path_dev = st.st_dev;
    holder->path_ino = st.st_ino;
    (void)snprintf(holder->path, sizeof(holder->path), "%s", path);
    if (listen(fd, 32) != 0) {
        close(fd);
        if (holder_path_is_owned(holder)) {
            (void)unlink(holder->path);
        }
        nx_fdholder_init(holder);
        owner_error(holder, "cannot listen on fdholder socket");
        return NX_ERR_IO;
    }
    holder->listen_fd = fd;
    holder->unlink_on_close = true;
    if (rules != NULL) {
        holder->rules_enabled = true;
        (void)snprintf(holder->rules_path, sizeof(holder->rules_path), "%s", rules);
    }
    return NX_OK;
}

nx_error nx_fdholder_open(nx_fdholder *holder, const char *path)
{
    return nx_fdholder_open_rules(holder, path, NULL);
}

void nx_fdholder_close(nx_fdholder *holder)
{
    size_t i;
    if (holder == NULL) {
        return;
    }
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        if (holder->entries[i].used) {
            close(holder->entries[i].fd);
        }
    }
    if (holder->listen_fd >= 0) {
        close(holder->listen_fd);
        /* Only the inode this holder created is removed; a pathname replaced
         * by another process is left alone. */
        if (holder->unlink_on_close && holder_path_is_owned(holder)) {
            (void)unlink(holder->path);
        }
    }
    nx_fdholder_init(holder);
}

