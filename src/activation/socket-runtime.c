#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <stdarg.h>
#include <stdatomic.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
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

static bool set_cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD);
    return flags >= 0 && fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

static bool set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

nx_error nx_socket_runtime_apply_policy(nx_socket_runtime *rt, const nx_socket_unit *unit)
{
    bool want_nonblock;
    int flags;
    int target;

    if (rt == NULL || unit == NULL || rt->fd < 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    want_nonblock = unit->accept && !rt->datagram &&
                    (rt->kind == NX_SOCKET_KIND_STREAM ||
                     rt->kind == NX_SOCKET_KIND_SEQPACKET);
    flags = fcntl(rt->fd, F_GETFL);
    if (flags < 0) {
        return NX_ERR_IO;
    }
    target = want_nonblock ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    if (!want_nonblock && rt->original_flags_valid &&
        (rt->original_flags & O_NONBLOCK) != 0) {
        /* Accept=no restores the descriptor's original blocking mode. */
        target |= O_NONBLOCK;
    }
    if (target != flags && fcntl(rt->fd, F_SETFL, target) != 0) {
        (void)fcntl(rt->fd, F_SETFL, flags);
        return NX_ERR_IO;
    }
    if (rt->kind == NX_SOCKET_KIND_STREAM || rt->kind == NX_SOCKET_KIND_SEQPACKET) {
        if (!rt->datagram && listen(rt->fd, (int)unit->backlog) != 0) {
            if (target != flags) {
                (void)fcntl(rt->fd, F_SETFL, flags);
            }
            return NX_ERR_IO;
        }
    }
    (void)snprintf(rt->description, sizeof(rt->description), "%s", unit->description);
    (void)snprintf(rt->service, sizeof(rt->service), "%s", unit->service);
    rt->accept = unit->accept;
    rt->layout = unit->layout;
    rt->max_connections = unit->max_connections;
    rt->max_connections_per_source = unit->max_connections_per_source;
    rt->trigger_limit_interval_sec = unit->trigger_limit_interval_sec;
    rt->trigger_limit_burst = unit->trigger_limit_burst;
    (void)snprintf(rt->fd_name, sizeof(rt->fd_name), "%s", unit->fd_name);
    (void)snprintf(rt->log_dir, sizeof(rt->log_dir), "%s", unit->log_dir);
    rt->trigger_window_start_ms = 0;
    rt->trigger_count = 0;
    return NX_OK;
}

nx_socket_runtime *nx_socket_reserve(nx_activation *act, const nx_socket_unit *unit,
                                     size_t unit_index, size_t endpoint_index)
{
    nx_socket_runtime *rt;
    size_t i, for_service = 0;
    uint64_t generation;
    if (act->socket_count >= NX_SOCKET_MAX) {
        set_error(act, "too many listeners (limit 16)");
        return NULL;
    }
    for (i = 0; i < act->socket_count; i++) {
        if (strcmp(act->sockets[i].service, unit->service) == 0) {
            for_service++;
        }
    }
    if (for_service >= NX_ACTIVATION_FD_MAX) {
        set_error(act, "too many listeners for service '%s' (max 8 fds)", unit->service);
        return NULL;
    }
    generation = act->socket_generation + 1u;
    if (generation == 0) {
        generation = 1u; /* 0 means "no endpoint"; never expose it */
    }
    act->socket_generation = generation;
    rt = &act->sockets[act->socket_count];
    memset(rt, 0, sizeof(*rt));
    rt->fd = -1;
    rt->generation = generation;
    rt->unit_index = unit_index;
    rt->endpoint_index = endpoint_index;
    rt->state = NX_SOCKET_STATE_CONFIGURED;
    (void)snprintf(rt->name, sizeof(rt->name), "%s", unit->name);
    (void)snprintf(rt->description, sizeof(rt->description), "%s", unit->description);
    (void)snprintf(rt->service, sizeof(rt->service), "%s", unit->service);
    rt->accept = unit->accept;
    rt->layout = unit->layout;
    rt->max_connections = unit->max_connections;
    rt->max_connections_per_source = unit->max_connections_per_source;
    rt->trigger_limit_interval_sec = unit->trigger_limit_interval_sec;
    rt->trigger_limit_burst = unit->trigger_limit_burst;
    (void)snprintf(rt->fd_name, sizeof(rt->fd_name), "%s", unit->fd_name);
    (void)snprintf(rt->log_dir, sizeof(rt->log_dir), "%s", unit->log_dir);
    return rt;
}

const char *nx_socket_state_name(nx_socket_state state)
{
    switch (state) {
    case NX_SOCKET_STATE_CONFIGURED: return "configured";
    case NX_SOCKET_STATE_BOUND: return "bound";
    case NX_SOCKET_STATE_LISTENING: return "listening";
    case NX_SOCKET_STATE_PAUSED: return "paused";
    case NX_SOCKET_STATE_STOPPING: return "stopping";
    case NX_SOCKET_STATE_STOPPED: return "stopped";
    case NX_SOCKET_STATE_FAILED: return "failed";
    default: return "unknown";
    }
}

void nx_socket_fail(nx_activation *act, nx_socket_runtime *rt, const char *message)
{
    if (rt != NULL) {
        rt->state = NX_SOCKET_STATE_FAILED;
        (void)snprintf(rt->last_error, sizeof(rt->last_error), "%s", message);
        nx_socket_event_disable(rt);
    }
    if (act != NULL) {
        (void)snprintf(act->last_error, sizeof(act->last_error), "%s", message);
    }
}

static _Atomic(nx_socket_flag_hook) flag_hook;

void nx_socket_set_flag_hook(nx_socket_flag_hook hook)
{
    atomic_store(&flag_hook, hook);
}

static bool apply_cloexec(int fd)
{
    nx_socket_flag_hook hook = atomic_load(&flag_hook);
    if (hook != NULL) {
        return hook(fd, true);
    }
    return set_cloexec(fd);
}

bool nx_socket_set_cloexec(int fd)
{
    return apply_cloexec(fd);
}

static bool apply_nonblock(int fd)
{
    nx_socket_flag_hook hook = atomic_load(&flag_hook);
    if (hook != NULL) {
        return hook(fd, false);
    }
    return set_nonblock(fd);
}

nx_error nx_socket_attach(nx_activation *act, const nx_socket_unit *unit,
                          nx_socket_source source, int fd, bool owns_path,
                          const char *owned_unix_path, nx_socket_runtime *rt)
{
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss), optlen = sizeof(int);
    int type = 0, accepting = 0;
    bool datagram;

    if (fd < 0) return NX_ERR_INVALID_ARGUMENT;
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &optlen) != 0 ||
        (type != SOCK_STREAM && type != SOCK_DGRAM && type != SOCK_SEQPACKET)) {
        set_error(act, "fd is not a stream/datagram/sequential packet socket for '%s'",
                  unit->name);
        return NX_ERR_INVALID_ARGUMENT;
    }
    datagram = type == SOCK_DGRAM;
    if (!datagram) {
        optlen = sizeof(accepting);
        if (getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &accepting, &optlen) != 0 ||
            accepting == 0) {
            set_error(act, "stream fd for '%s' is not a confirmed listener", unit->name);
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    if (unit->accept && datagram) {
        set_error(act, "Accept=yes requires a stream endpoint for '%s'", unit->name);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!apply_cloexec(fd)) {
        set_error(act, "cannot set CLOEXEC for '%s'", unit->name);
        return NX_ERR_IO;
    }
    rt->original_flags = fcntl(fd, F_GETFL);
    rt->original_flags_valid = rt->original_flags >= 0;
    if (unit->accept && !datagram && !apply_nonblock(fd)) {
        set_error(act, "cannot set nonblocking for '%s'", unit->name);
        return NX_ERR_IO;
    }
    rt->source = source;
    rt->kind = datagram ? NX_SOCKET_KIND_DATAGRAM
               : type == SOCK_SEQPACKET ? NX_SOCKET_KIND_SEQPACKET
                                       : NX_SOCKET_KIND_STREAM;
    rt->fd = fd;
    rt->datagram = datagram;
    rt->armed = true;
    rt->state = NX_SOCKET_STATE_BOUND;
    rt->owns_path = owns_path;
    rt->unix_path[0] = '\0';
    rt->port = 0;
    memset(&ss, 0, sizeof(ss));
    if (getsockname(fd, (struct sockaddr *)&ss, &slen) == 0) {
        if (ss.ss_family == AF_UNIX) {
            const struct sockaddr_un *un = (const struct sockaddr_un *)(const void *)&ss;
            (void)snprintf(rt->unix_path, sizeof(rt->unix_path), "%s", un->sun_path);
        } else if (ss.ss_family == AF_INET) {
            rt->port = ntohs(((const struct sockaddr_in *)(const void *)&ss)->sin_port);
        } else if (ss.ss_family == AF_INET6) {
            rt->port = ntohs(((const struct sockaddr_in6 *)(const void *)&ss)->sin6_port);
        }
    }
    if (owns_path && owned_unix_path != NULL)
        (void)snprintf(rt->unix_path, sizeof(rt->unix_path), "%s", owned_unix_path);
    rt->state = NX_SOCKET_STATE_LISTENING;
    return NX_OK;
}
