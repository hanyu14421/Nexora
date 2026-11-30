#define _POSIX_C_SOURCE 200809L

/* FD Holder pathname ownership: bind(), identity capture and stale-socket
 * cleanup.
 *
 * Security model: the socket's parent directory is a runtime precondition.
 * It is opened once with O_NOFOLLOW and verified as a real directory owned by
 * this euid and not writable by group/other. Every later identity check and
 * unlink goes through that dirfd with the basename, so an untrusted process
 * cannot replace the pathname between a stat and an unlink. Linux has no
 * atomic "unlink if inode matches", so this directory permission boundary —
 * not the dev/ino comparison alone — is what closes the TOCTOU window. */
#include "fdholder-internal.h"

#include <errno.h>
#include <fcntl.h>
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

/* Split path into dirfd + basename. The directory must be a trusted private
 * directory: no symlink, owned by euid, group/other not writable. */
static int open_trusted_parent(const char *path, char *base, size_t base_cap)
{
    char dir[NX_FDHOLDER_PATH_MAX];
    const char *slash = strrchr(path, '/');
    struct stat st;
    int fd;

    if (slash == NULL) {
        (void)snprintf(dir, sizeof(dir), ".");
        (void)snprintf(base, base_cap, "%s", path);
    } else if (slash == path) {
        (void)snprintf(dir, sizeof(dir), "/");
        (void)snprintf(base, base_cap, "%s", slash + 1);
    } else {
        size_t len = (size_t)(slash - path);
        if (len >= sizeof(dir)) {
            return -1;
        }
        memcpy(dir, path, len);
        dir[len] = '\0';
        (void)snprintf(base, base_cap, "%s", slash + 1);
    }
    if (base[0] == '\0' || strchr(base, '/') != NULL) {
        errno = EINVAL;
        return -1;
    }
    fd = open(dir, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        (void)close(fd);
        errno = EACCES;
        return -1;
    }
    return fd;
}

/* Bind/connect through /proc/self/fd/<dirfd>/<base> so the operation is tied
 * to the directory object opened at validation time. Linux AF_UNIX has no
 * bindat(); a plain pathname would re-resolve ancestors and could land in a
 * different directory after a concurrent rename. /proc must be mounted. */
static int proc_dir_path(int dirfd, const char *base, char *out, size_t cap)
{
    int n = snprintf(out, cap, "/proc/self/fd/%d/%s", dirfd, base);

    /* snprintf() NUL-terminates on truncation, so strlen() can never detect
     * it. Check the return value instead: a truncated procfs path must fail
     * before bind() could create a socket under a shortened basename. */
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return 0;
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

static bool same_socket(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && S_ISSOCK(a->st_mode);
}

/* Remove a stale socket only while the directory entry still refers to the
 * exact inode probed as dead. The dirfd was verified at open time, so no
 * untrusted writer can change the entry underneath us. */
static int unlink_stale_socket(int dirfd, const char *base, const char *path,
                               const struct stat *probed)
{
    struct stat now;

    if (fstatat(dirfd, base, &now, AT_SYMLINK_NOFOLLOW) != 0 || !same_socket(probed, &now) ||
        socket_is_live(path) != 0) {
        return 0; /* replaced or revived: not ours to remove */
    }
    return unlinkat(dirfd, base, 0) == 0 ? 1 : 0;
}

static bool holder_path_is_owned(const nx_fdholder *holder)
{
    struct stat st;

    if (!holder->path_identity_valid || holder->dir_fd < 0 || holder->base[0] == '\0') {
        return false;
    }
    if (fstatat(holder->dir_fd, holder->base, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISSOCK(st.st_mode)) {
        return false;
    }
    return st.st_dev == holder->path_dev && st.st_ino == holder->path_ino;
}

nx_error nx_fdholder_open_rules(nx_fdholder *holder, const char *path, const char *rules)
{
    struct sockaddr_un addr;
    struct stat st;
    char base[NX_FDHOLDER_PATH_MAX];
    char sock_path[sizeof(addr.sun_path)];
    int dirfd;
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
    dirfd = open_trusted_parent(path, base, sizeof(base));
    if (dirfd < 0) {
        nx_fdholder_init(holder);
        owner_error(holder, "fdholder parent directory is missing, a symlink, "
                                   "not owned by this user, or writable by others");
        return NX_ERR_PERMISSION;
    }
    nx_fdholder_init(holder);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        (void)close(dirfd);
        owner_error(holder, "cannot create fdholder socket");
        return NX_ERR_IO;
    }
    if (proc_dir_path(dirfd, base, sock_path, sizeof(sock_path)) != 0) {
        (void)close(fd);
        (void)close(dirfd);
        owner_error(holder, "fdholder path is too long for /proc dirfd lookup");
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);
    if (fstatat(dirfd, base, &st, AT_SYMLINK_NOFOLLOW) == 0) {
        int live;
        if (!S_ISSOCK(st.st_mode)) {
            (void)close(fd);
            (void)close(dirfd);
            owner_error(holder, "fdholder path exists and is not a socket");
            return NX_ERR_CONFLICT;
        }
        live = socket_is_live(sock_path);
        if (live != 0) {
            (void)close(fd);
            (void)close(dirfd);
            owner_error(holder, live > 0 ? "fdholder socket is already active"
                                                : "cannot probe existing fdholder socket");
            return NX_ERR_CONFLICT;
        }
        (void)unlink_stale_socket(dirfd, base, sock_path, &st);
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        /* Lost the race to another creator after the stale probe. Re-probe and
         * retry at most once, only when the winner is a dead socket. */
        struct stat raced;
        if (errno == EADDRINUSE && fstatat(dirfd, base, &raced, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISSOCK(raced.st_mode) && socket_is_live(sock_path) == 0 &&
            unlink_stale_socket(dirfd, base, sock_path, &raced) == 1 &&
            bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            /* retried successfully */
        } else {
            (void)close(fd);
            (void)close(dirfd);
            owner_error(holder, "cannot bind fdholder socket");
            return NX_ERR_IO;
        }
    }
    /* Bind through the dirfd path then fstatat the same directory entry: if a
     * different node appeared, do not record it as ours and do not listen on
     * it. Rollback may remove a node only when it is visibly a socket under
     * the trusted dirfd; a non-socket replacement is never touched. */
    if (fstatat(dirfd, base, &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISSOCK(st.st_mode)) {
        if (fstatat(dirfd, base, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISSOCK(st.st_mode)) {
            (void)unlinkat(dirfd, base, 0);
        }
        (void)close(fd);
        (void)close(dirfd);
        owner_error(holder, "fdholder socket identity is unreadable after bind");
        return NX_ERR_IO;
    }
    holder->path_identity_valid = true;
    holder->path_dev = st.st_dev;
    holder->path_ino = st.st_ino;
    holder->dir_fd = dirfd;
    (void)snprintf(holder->path, sizeof(holder->path), "%s", path);
    (void)snprintf(holder->base, sizeof(holder->base), "%s", base);
    if (listen(fd, 32) != 0) {
        (void)close(fd);
        if (holder_path_is_owned(holder)) {
            (void)unlinkat(dirfd, holder->base, 0);
        }
        (void)close(dirfd);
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

static void close_listener(nx_fdholder *holder)
{
    if (holder->listen_fd < 0) {
        return;
    }
    close(holder->listen_fd);
    holder->listen_fd = -1;
    /* Only the inode this holder created is removed; a pathname replaced
     * by another process is left alone. */
    if (holder->unlink_on_close && holder->dir_fd >= 0 && holder->base[0] != '\0' &&
        holder_path_is_owned(holder)) {
        (void)unlinkat(holder->dir_fd, holder->base, 0);
    }
    holder->unlink_on_close = false;
}

nx_error nx_fdholder_drain(nx_fdholder *holder)
{
    if (holder == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (holder->listen_fd >= 0) {
        close_listener(holder);
    }
    return NX_OK;
}

bool nx_fdholder_drained(nx_fdholder *holder)
{
    size_t i;

    if (holder == NULL || holder->listen_fd >= 0) {
        return false;
    }
    nx_fdh_expire_entries(holder);
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        if (holder->entries[i].used && holder->entries[i].leased) {
            return false;
        }
    }
    return true;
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
    close_listener(holder);
    if (holder->dir_fd >= 0) {
        (void)close(holder->dir_fd);
    }
    nx_fdholder_init(holder);
}
