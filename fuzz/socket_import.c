#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static unsigned fail_mode;

static bool fuzz_flag_hook(int fd, bool cloexec)
{
    int flags;
    if ((fail_mode == 1u && cloexec) || (fail_mode == 2u && !cloexec)) return false;
    if (cloexec) {
        flags = fcntl(fd, F_GETFD);
        return flags >= 0 && fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
    }
    flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static int make_listener(void)
{
    struct sockaddr_in addr;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 4) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_activation act;
    nx_socket_unit unit;
    int fd = -1;
    unsigned mode = size == 0 ? 0u : (unsigned)data[0] % 6u;
    int flags;
    nx_error err;

    nx_activation_init(&act);
    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "fuzz.socket");
    (void)snprintf(unit.service, sizeof(unit.service), "fuzz.service");
    unit.accept = mode == 1u || mode == 3u || mode == 5u;

    if (mode <= 2u || mode == 5u) {
        fd = make_listener();
    } else {
        fd = socket(AF_INET, SOCK_DGRAM, 0);
    }
    if (fd < 0) return 0;

    fail_mode = mode == 5u ? 1u : (mode == 1u && size > 1u &&
                                  (data[1] & 1u) != 0 ? 2u : 0u);
    nx_socket_set_flag_hook(fail_mode == 0u ? NULL : fuzz_flag_hook);
    err = nx_activation_import_fd(&act, &unit, fd);
    nx_socket_set_flag_hook(NULL);
    fail_mode = 0;

    if (err == NX_OK) {
        const nx_socket_runtime *rt = nx_activation_find(&act, unit.name);
        if (rt == NULL || rt->fd != fd) __builtin_trap();
        flags = fcntl(fd, F_GETFD);
        if (flags < 0 || (flags & FD_CLOEXEC) == 0) __builtin_trap();
        if (unit.accept) {
            flags = fcntl(fd, F_GETFL);
            if (flags < 0 || (flags & O_NONBLOCK) == 0) __builtin_trap();
        }
        nx_activation_rearm(&act, unit.service);
        nx_activation_set_backpressure(&act, unit.name, true);
        nx_activation_set_backpressure(&act, unit.name, false);
        if (nx_activation_close(&act) != NX_OK) __builtin_trap();
    } else {
        if (act.socket_count != 0 || fcntl(fd, F_GETFD) != -1 || errno != EBADF) {
            __builtin_trap();
        }
    }
    if (nx_activation_close(&act) != NX_OK || act.socket_count != 0) __builtin_trap();
    return 0;
}
