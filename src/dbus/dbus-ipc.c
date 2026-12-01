#define _POSIX_C_SOURCE 200809L

#include "dbus-ipc.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define DBUS_IPC_MAX 8192
#define DBUS_IPC_TIMEOUT_MS 3000

static int connect_control(const char *path)
{
    struct sockaddr_un un;
    int fd;

    if (path == NULL || strlen(path) >= sizeof(un.sun_path)) {
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX;
    (void)snprintf(un.sun_path, sizeof(un.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&un, sizeof(un)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static bool wait_fd(int fd, short events)
{
    struct pollfd pfd = {.fd = fd, .events = events};

    for (;;) {
        int rc = poll(&pfd, 1, DBUS_IPC_TIMEOUT_MS);

        if (rc > 0) {
            return (pfd.revents & events) != 0;
        }
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
}

static bool read_line(int fd, char *line, size_t cap)
{
    size_t len = 0;

    while (len + 1u < cap) {
        char ch;

        if (!wait_fd(fd, POLLIN)) {
            return false;
        }
        if (read(fd, &ch, 1) != 1) {
            return false;
        }
        if (ch == '\n') {
            line[len] = '\0';
            return true;
        }
        line[len++] = ch;
    }
    return false;
}

static bool send_request(int fd, const char *request)
{
    char line[256];

    (void)snprintf(line, sizeof(line), "%s\n", request);
    if (!wait_fd(fd, POLLOUT)) {
        return false;
    }
    return write(fd, line, strlen(line)) == (ssize_t)strlen(line);
}

static bool welcome(int fd)
{
    char line[512];

    return read_line(fd, line, sizeof(line));
}

int nx_dbus_ipc_request(const char *control, const char *request, char *out, size_t cap,
                        char *err, size_t err_cap)
{
    int fd;
    char line[1024];
    size_t used = 0;
    bool multi = strcmp(request, "list") == 0 || strncmp(request, "subscribe", 9) == 0;

    fd = connect_control(control);
    if (fd < 0) {
        (void)snprintf(err, err_cap, "cannot connect to %s: %s", control, strerror(errno));
        return -1;
    }
    if (!welcome(fd)) {
        (void)snprintf(err, err_cap, "no NXIPC/1 welcome from %s", control);
        (void)close(fd);
        return -1;
    }
    if (!send_request(fd, request)) {
        (void)snprintf(err, err_cap, "cannot send NXIPC/1 request");
        (void)close(fd);
        return -1;
    }
    out[0] = '\0';
    for (;;) {
        size_t len;

        if (!read_line(fd, line, sizeof(line))) {
            (void)snprintf(err, err_cap, "timeout waiting for NXIPC/1 response");
            (void)close(fd);
            return -1;
        }
        if (used + strlen(line) + 2u >= cap) {
            (void)snprintf(err, err_cap, "NXIPC/1 response exceeds %u bytes", (unsigned)cap);
            (void)close(fd);
            return -1;
        }
        len = strlen(line);
        memcpy(out + used, line, len);
        used += len;
        out[used++] = '\n';
        out[used] = '\0';
        if (strncmp(line, "END ", 4) == 0 || strncmp(line, "ERR ", 4) == 0) {
            break;
        }
        if (!multi) {
            break;
        }
    }
    (void)close(fd);
    return 0;
}

int nx_dbus_ipc_subscribe(const char *control, char *err, size_t err_cap)
{
    int fd;
    int flags;
    char line[1024];

    fd = connect_control(control);
    if (fd < 0) {
        (void)snprintf(err, err_cap, "cannot connect to %s: %s", control, strerror(errno));
        return -1;
    }
    if (!welcome(fd) || !send_request(fd, "subscribe since=0") ||
        !read_line(fd, line, sizeof(line))) {
        (void)snprintf(err, err_cap, "cannot subscribe to %s", control);
        (void)close(fd);
        return -1;
    }
    if (strncmp(line, "ERR ", 4) == 0) {
        (void)snprintf(err, err_cap, "subscribe rejected: %s", line);
        (void)close(fd);
        return -1;
    }
    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        (void)snprintf(err, err_cap, "cannot set subscription non-blocking");
        (void)close(fd);
        return -1;
    }
    return fd;
}
