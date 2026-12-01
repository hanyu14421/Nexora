#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static void set_error(nx_activation *act, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

static void set_error(nx_activation *act, const char *fmt, ...)
{
    va_list args;

    if (act == NULL) {
        return;
    }
    va_start(args, fmt);
    (void)vsnprintf(act->last_error, sizeof(act->last_error), fmt, args);
    va_end(args);
}

nx_error nx_socket_create_fifo(nx_activation *act, const nx_socket_unit *unit, const char *path,
                                nx_socket_runtime *out)
{
    struct stat st;
    bool created = false;
    int fd;

    {
        char message[160];

        if (nx_socket_ensure_parent_dirs(path, unit->directory_mode, message,
                                         sizeof(message)) != 0) {
            set_error(act, "%s", message);
            return NX_ERR_IO;
        }
    }
    if (lstat(path, &st) != 0) {
        if (errno != ENOENT) {
            set_error(act, "cannot stat FIFO %s: %s", path, strerror(errno));
            return NX_ERR_IO;
        }
        if (mkfifo(path, (mode_t)unit->mode) != 0) {
            set_error(act, "mkfifo failed for %s: %s", path, strerror(errno));
            return NX_ERR_IO;
        }
        created = true;
        if (lstat(path, &st) != 0 || !S_ISFIFO(st.st_mode)) {
            set_error(act, "cannot identify created FIFO %s: %s", path, strerror(errno));
            (void)unlink(path);
            return NX_ERR_IO;
        }
    } else if (!S_ISFIFO(st.st_mode)) {
        set_error(act, "existing path %s is not a FIFO", path);
        return NX_ERR_PARSE;
    }
    fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        set_error(act, "open FIFO failed for %s: %s", path, strerror(errno));
        if (created) {
            (void)unlink(path);
        }
        return NX_ERR_IO;
    }
    out->path_dev = st.st_dev;
    out->path_ino = st.st_ino;
    out->path_identity_valid = true;
    if (nx_socket_chmod_owned(path, (mode_t)unit->mode, out) != 0) {
        set_error(act, "chmod failed for %s: %s", path, strerror(errno));
        close(fd);
        if (created) {
            (void)nx_socket_unlink_owned(path, out);
        }
        return NX_ERR_IO;
    }
    {
        char message[160];

        if (nx_socket_chown_owned(path, unit, out, message, sizeof(message)) != 0) {
            set_error(act, "%s", message);
            close(fd);
            if (created) {
                (void)nx_socket_unlink_owned(path, out);
            }
            return NX_ERR_IO;
        }
        if (nx_socket_symlinks_create(unit, path, out, message, sizeof(message)) != 0) {
            set_error(act, "%s", message);
            close(fd);
            if (created) {
                (void)nx_socket_unlink_owned(path, out);
            }
            return NX_ERR_IO;
        }
    }
    out->source = NX_SOCKET_SOURCE_BIND;
    out->kind = NX_SOCKET_KIND_FIFO;
    out->fd = fd;
    out->datagram = false;
    out->armed = true;
    out->owns_path = created;
    (void)snprintf(out->unix_path, sizeof(out->unix_path), "%s", path);
    out->port = 0;
    out->state = NX_SOCKET_STATE_LISTENING;
    return NX_OK;
}


nx_error nx_socket_create_netlink(nx_activation *act, const nx_socket_unit *unit,
                                  const nx_socket_endpoint *endpoint, nx_socket_runtime *out)
{
    struct sockaddr_nl sa;
    int fd;

    fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK,
                endpoint->netlink_family);
    if (fd < 0) {
        set_error(act, "netlink socket() failed for '%s': %s", endpoint->address,
                  strerror(errno));
        return NX_ERR_IO;
    }
    {
        char message[160];

        if (nx_socket_apply_options(unit, fd, AF_NETLINK, SOCK_RAW, endpoint->address,
                                    message, sizeof(message)) != NX_OK) {
            set_error(act, "%s", message);
            close(fd);
            return NX_ERR_IO;
        }
    }
    memset(&sa, 0, sizeof(sa));
    sa.nl_family = AF_NETLINK;
    sa.nl_groups = (unsigned)endpoint->netlink_groups;
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        set_error(act, "netlink bind failed for '%s': %s", endpoint->address,
                  strerror(errno));
        close(fd);
        return NX_ERR_IO;
    }
    out->source = NX_SOCKET_SOURCE_BIND;
    out->kind = NX_SOCKET_KIND_NETLINK;
    out->fd = fd;
    out->datagram = false;
    out->armed = true;
    out->owns_path = false;
    out->port = 0;
    out->state = NX_SOCKET_STATE_LISTENING;
    (void)unit;
    return NX_OK;
}

nx_error nx_socket_create_special(nx_activation *act, const nx_socket_unit *unit, const char *path,
                                  nx_socket_runtime *out)
{
    struct stat st;
    int fd;

    fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) {
        set_error(act, "cannot open special file %s: %s", path, strerror(errno));
        return NX_ERR_IO;
    }
    if (fstat(fd, &st) != 0 || (!S_ISCHR(st.st_mode) && !S_ISBLK(st.st_mode))) {
        set_error(act, "path %s is not a character/block special file", path);
        close(fd);
        return NX_ERR_PARSE;
    }
    out->source = NX_SOCKET_SOURCE_BIND;
    out->kind = NX_SOCKET_KIND_SPECIAL;
    out->fd = fd;
    out->datagram = false;
    out->armed = true;
    out->owns_path = false;
    (void)snprintf(out->unix_path, sizeof(out->unix_path), "%s", path);
    out->port = 0;
    out->state = NX_SOCKET_STATE_LISTENING;
    (void)unit;
    return NX_OK;
}
