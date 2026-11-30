#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int link_matches(const char *path, const char *target)
{
    char current[NX_SOCKET_ADDR_MAX];
    ssize_t n;

    n = readlink(path, current, sizeof(current) - 1);
    if (n < 0) {
        return errno == ENOENT ? 0 : -1;
    }
    current[n] = '\0';
    return strcmp(current, target) == 0 ? 1 : 0;
}

int nx_socket_symlinks_create(const nx_socket_unit *unit, const char *target,
                              nx_socket_runtime *rt, char *err, size_t cap)
{
    unsigned i;

    for (i = 0; i < unit->symlink_count; i++) {
        const char *path = unit->symlinks[i];

        if (symlink(target, path) != 0) {
            (void)snprintf(err, cap, "symlink %s -> %s failed: %s", path, target,
                           strerror(errno));
            nx_socket_symlinks_remove(unit, target, rt);
            return -1;
        }
        rt->symlinks_created |= 1u << i;
    }
    return 0;
}

void nx_socket_symlinks_remove(const nx_socket_unit *unit, const char *target,
                               nx_socket_runtime *rt)
{
    unsigned i;

    for (i = 0; i < unit->symlink_count; i++) {
        const char *path = unit->symlinks[i];

        if ((rt->symlinks_created & (1u << i)) == 0) {
            continue;
        }
        if (link_matches(path, target) == 1) {
            (void)unlink(path);
        }
        rt->symlinks_created &= ~(1u << i);
    }
}
