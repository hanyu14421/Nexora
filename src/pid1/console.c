#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/console.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int open_write(const char *path)
{
    int fd;

    do {
        fd = open(path, O_WRONLY | O_NOCTTY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    return fd;
}

nx_error nx_pid1_console_open(nx_pid1_console *console, const char *path)
{
    if (console == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    console->fd = -1;
    console->owns_fd = false;

    if (path != NULL) {
        int fd = open_write(path);
        if (fd < 0) {
            return NX_ERR_IO;
        }
        console->fd = fd;
        console->owns_fd = true;
        return NX_OK;
    }
    {
        int fd = open_write("/dev/console");
        if (fd >= 0) {
            console->fd = fd;
            console->owns_fd = true;
            return NX_OK;
        }
    }
    {
        int fd = open_write("/dev/tty");
        if (fd >= 0) {
            console->fd = fd;
            console->owns_fd = true;
            return NX_OK;
        }
    }
    /* stderr belongs to the caller; never close it with this handle. */
    console->fd = STDERR_FILENO;
    console->owns_fd = false;
    return NX_OK;
}

void nx_pid1_console_close(nx_pid1_console *console)
{
    if (console == NULL) {
        return;
    }
    if (console->owns_fd && console->fd >= 0) {
        (void)close(console->fd);
    }
    console->fd = -1;
    console->owns_fd = false;
}

static void write_all(int fd, const char *text, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, text, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        text += (size_t)n;
        len -= (size_t)n;
    }
}

void nx_pid1_console_write(nx_pid1_console *console, const char *fmt, ...)
{
    char line[1024];
    va_list ap;
    int n;
    int fd;

    if (fmt == NULL) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= sizeof(line)) {
        n = (int)(sizeof(line) - 1u);
    }
    fd = console != NULL && console->fd >= 0 ? console->fd : STDERR_FILENO;
    write_all(fd, line, (size_t)n);
}
