#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "nexora/activation/fdholder.h"
#include "activation-poll.h"
#include "socket-internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef SO_REUSEPORT
#define SO_REUSEPORT 15
#endif
#ifndef IP_FREEBIND
#define IP_FREEBIND 15
#endif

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

static nx_error parse_inet_address(nx_activation *act, const char *addr, int *family,
                                   struct sockaddr_storage *ss, unsigned *port)
{
    char hostbuf[64];
    unsigned long p;
    char *end = NULL;

    memset(ss, 0, sizeof(*ss));
    if (addr[0] == '[') {
        const char *close_br = strchr(addr, ']');
        size_t n;
        if (close_br == NULL || close_br[0] == '\0' || close_br[1] != ':') {
            set_error(act, "invalid bracketed IPv6 socket address: %s", addr);
            return NX_ERR_PARSE;
        }
        n = (size_t)(close_br - (addr + 1));
        if (n == 0 || n >= sizeof(hostbuf)) {
            set_error(act, "invalid IPv6 host: %s", addr);
            return NX_ERR_PARSE;
        }
        memcpy(hostbuf, addr + 1, n);
        hostbuf[n] = '\0';
        p = strtoul(close_br + 2, &end, 10);
        if (end == NULL || *end != '\0' || close_br[2] == '\0' || p > 65535ul) {
            set_error(act, "invalid port for socket address: %s", addr);
            return NX_ERR_PARSE;
        }
        {
            struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)(void *)ss;
            if (inet_pton(AF_INET6, hostbuf, &sa6->sin6_addr) != 1) {
                set_error(act, "invalid IPv6 address: %s", hostbuf);
                return NX_ERR_PARSE;
            }
            sa6->sin6_family = AF_INET6;
            sa6->sin6_port = htons((unsigned short)p);
        }
        *family = AF_INET6;
        *port = (unsigned)p;
        return NX_OK;
    }
    {
        const char *colon = strrchr(addr, ':');
        if (colon != NULL && strchr(addr, ':') != colon) {
            set_error(act, "IPv6 addresses must use [address]:port: %s", addr);
            return NX_ERR_PARSE;
        }
        if (colon == NULL) {
            p = strtoul(addr, &end, 10);
            if (end == NULL || *end != '\0' || p > 65535ul) {
                set_error(act, "invalid port for socket address: %s", addr);
                return NX_ERR_PARSE;
            }
            (void)snprintf(hostbuf, sizeof(hostbuf), "*");
        } else {
            size_t n = (size_t)(colon - addr);
            if (n >= sizeof(hostbuf)) {
                set_error(act, "socket host too long: %s", addr);
                return NX_ERR_PARSE;
            }
            memcpy(hostbuf, addr, n);
            hostbuf[n] = '\0';
            p = strtoul(colon + 1, &end, 10);
            if (end == NULL || *end != '\0' || p > 65535ul || colon[1] == '\0') {
                set_error(act, "invalid port for socket address: %s", addr);
                return NX_ERR_PARSE;
            }
        }
        *port = (unsigned)p;
        {
            struct sockaddr_in *sa4 = (struct sockaddr_in *)(void *)ss;
            sa4->sin_family = AF_INET;
            sa4->sin_port = htons((unsigned short)p);
            if (hostbuf[0] == '\0' || strcmp(hostbuf, "*") == 0) {
                sa4->sin_addr.s_addr = htonl(INADDR_ANY);
            } else if (strcmp(hostbuf, "localhost") == 0) {
                sa4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            } else if (inet_pton(AF_INET, hostbuf, &sa4->sin_addr) != 1) {
                set_error(act, "invalid IPv4 address: %s", hostbuf);
                return NX_ERR_PARSE;
            }
        }
        *family = AF_INET;
        return NX_OK;
    }
}

static nx_error apply_socket_options(nx_activation *act, const nx_socket_unit *unit, int fd,
                                     int family, int type, const char *addr)
{
    int one = 1;

    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (unit->reuse_port && setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one)) != 0) {
        set_error(act, "SO_REUSEPORT failed for %s: %s", addr, strerror(errno));
        return NX_ERR_IO;
    }
    if (unit->keep_alive && setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one)) != 0) {
        set_error(act, "SO_KEEPALIVE failed for %s: %s", addr, strerror(errno));
        return NX_ERR_IO;
    }
    if (unit->no_delay && type == SOCK_STREAM &&
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) != 0) {
        set_error(act, "TCP_NODELAY failed for %s: %s", addr, strerror(errno));
        return NX_ERR_IO;
    }
    if (unit->free_bind && setsockopt(fd, IPPROTO_IP, IP_FREEBIND, &one, sizeof(one)) != 0) {
        set_error(act, "IP_FREEBIND failed for %s: %s", addr, strerror(errno));
        return NX_ERR_IO;
    }
    if (unit->broadcast && setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one)) != 0) {
        set_error(act, "SO_BROADCAST failed for %s: %s", addr, strerror(errno));
        return NX_ERR_IO;
    }
    if (family == AF_INET6) {
        int v6only = unit->ipv6_only ? 1 : 0;
        if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) != 0) {
            set_error(act, "IPV6_V6ONLY failed for %s: %s", addr, strerror(errno));
            return NX_ERR_IO;
        }
    }
    return NX_OK;
}

static nx_error create_inet(nx_activation *act, const nx_socket_unit *unit, const char *addr,
                            bool datagram, nx_socket_runtime *out)
{
    int fd;
    int type = datagram ? SOCK_DGRAM : SOCK_STREAM;
    struct sockaddr_storage ss;
    unsigned port = 0;
    int family = AF_INET;
    socklen_t sslen;

    if (parse_inet_address(act, addr, &family, &ss, &port) != NX_OK) {
        return NX_ERR_PARSE;
    }
    (void)port;
    fd = socket(family, type, 0);
    if (fd < 0) {
        set_error(act, "socket() failed for %s: %s", addr, strerror(errno));
        return NX_ERR_IO;
    }
    if (!set_cloexec(fd)) {
        set_error(act, "cannot set CLOEXEC for %s: %s", addr, strerror(errno));
        close(fd);
        return NX_ERR_IO;
    }
    if (apply_socket_options(act, unit, fd, family, type, addr) != NX_OK) {
        close(fd);
        return NX_ERR_IO;
    }
    sslen = family == AF_INET6 ? (socklen_t)sizeof(struct sockaddr_in6)
                               : (socklen_t)sizeof(struct sockaddr_in);
    if (bind(fd, (struct sockaddr *)&ss, sslen) != 0) {
        set_error(act, "bind failed for %s: %s", addr, strerror(errno));
        close(fd);
        return NX_ERR_IO;
    }
    out->state = NX_SOCKET_STATE_BOUND;
    if (!datagram && listen(fd, (int)unit->backlog) != 0) {
        set_error(act, "listen failed for %s: %s", addr, strerror(errno));
        close(fd);
        return NX_ERR_IO;
    }
    if (unit->accept && !datagram && !set_nonblock(fd)) {
        set_error(act, "cannot set nonblocking for %s: %s", addr, strerror(errno));
        close(fd);
        return NX_ERR_IO;
    }
    {
        struct sockaddr_storage bound;
        socklen_t slen = sizeof(bound);
        if (getsockname(fd, (struct sockaddr *)&bound, &slen) != 0) {
            set_error(act, "getsockname failed for %s: %s", addr, strerror(errno));
            close(fd);
            return NX_ERR_IO;
        }
        if (bound.ss_family == AF_INET) {
            out->port = ntohs(((struct sockaddr_in *)(void *)&bound)->sin_port);
        } else if (bound.ss_family == AF_INET6) {
            out->port = ntohs(((struct sockaddr_in6 *)(void *)&bound)->sin6_port);
        }
    }
    out->source = NX_SOCKET_SOURCE_BIND;
    out->kind = datagram ? NX_SOCKET_KIND_DATAGRAM : NX_SOCKET_KIND_STREAM;
    out->fd = fd;
    out->datagram = datagram;
    out->armed = true;
    out->owns_path = false;
    out->state = NX_SOCKET_STATE_LISTENING;
    return NX_OK;
}

static nx_error create_unix(nx_activation *act, const nx_socket_unit *unit, const char *addr,
                            bool datagram, nx_socket_runtime *out)
{
    int fd;
    int type = datagram ? SOCK_DGRAM : SOCK_STREAM;
    struct sockaddr_un sa;

    if (strlen(addr) >= sizeof(sa.sun_path)) {
        set_error(act, "Unix socket path too long: %s", addr);
        return NX_ERR_PARSE;
    }
    fd = socket(AF_UNIX, type, 0);
    if (fd < 0) {
        set_error(act, "socket() failed for %s: %s", addr, strerror(errno));
        return NX_ERR_IO;
    }
    if (!set_cloexec(fd)) {
        set_error(act, "cannot set CLOEXEC for %s: %s", addr, strerror(errno));
        close(fd);
        return NX_ERR_IO;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    (void)snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", addr);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        set_error(act, "bind failed for %s: %s", addr, strerror(errno));
        close(fd);
        return NX_ERR_IO;
    }
    out->state = NX_SOCKET_STATE_BOUND;
    {
        struct stat st;

        if (lstat(addr, &st) != 0 || !S_ISSOCK(st.st_mode)) {
            set_error(act, "cannot identify bound socket %s: %s", addr, strerror(errno));
            close(fd);
            (void)unlink(addr);
            return NX_ERR_IO;
        }
        out->path_dev = st.st_dev;
        out->path_ino = st.st_ino;
        out->path_identity_valid = true;
    }
    if (nx_socket_chmod_owned(addr, (mode_t)unit->mode, out) != 0) {
        set_error(act, "chmod failed for %s: %s", addr, strerror(errno));
        close(fd);
        (void)nx_socket_unlink_owned(addr, out);
        return NX_ERR_IO;
    }
    if (!datagram && listen(fd, (int)unit->backlog) != 0) {
        set_error(act, "listen failed for %s: %s", addr, strerror(errno));
        close(fd);
        (void)nx_socket_unlink_owned(addr, out);
        return NX_ERR_IO;
    }
    if (unit->accept && !datagram && !set_nonblock(fd)) {
        set_error(act, "cannot set nonblocking for %s: %s", addr, strerror(errno));
        close(fd);
        (void)nx_socket_unlink_owned(addr, out);
        return NX_ERR_IO;
    }
    out->source = NX_SOCKET_SOURCE_BIND;
    out->kind = datagram ? NX_SOCKET_KIND_DATAGRAM : NX_SOCKET_KIND_STREAM;
    out->fd = fd;
    out->datagram = datagram;
    out->armed = true;
    out->owns_path = true;
    (void)snprintf(out->unix_path, sizeof(out->unix_path), "%s", addr);
    out->port = 0;
    out->state = NX_SOCKET_STATE_LISTENING;
    return NX_OK;
}

static nx_error add_runtime(nx_activation *act, size_t unit_index, const nx_socket_unit *unit,
                            size_t endpoint_index, const nx_socket_endpoint *endpoint)
{
    nx_socket_runtime *rt = nx_socket_reserve(act, unit, unit_index, endpoint_index);
    if (rt == NULL) {
        return NX_ERR_PARSE;
    }
    if (endpoint->source == NX_SOCKET_SOURCE_BIND) {
        if (endpoint->address[0] == '/') {
            if (create_unix(act, unit, endpoint->address,
                            endpoint->kind == NX_SOCKET_KIND_DATAGRAM, rt) != NX_OK) {
                return NX_ERR_IO;
            }
        } else {
            if (create_inet(act, unit, endpoint->address,
                            endpoint->kind == NX_SOCKET_KIND_DATAGRAM, rt) != NX_OK) {
                return NX_ERR_IO;
            }
        }
    } else if (endpoint->source == NX_SOCKET_SOURCE_FDHOLDER) {
        int fd = -1;
        nx_error err = nx_fdholder_retrieve(endpoint->provider, endpoint->provider_id, false, &fd);
        if (err != NX_OK) {
            set_error(act, "cannot retrieve '%s' from fdholder '%s'", endpoint->provider_id,
                      endpoint->provider);
            return err;
        }
        err = nx_socket_attach(act, unit, NX_SOCKET_SOURCE_FDHOLDER, fd, false, NULL, rt);
        if (err != NX_OK) {
            close(fd);
            return err;
        }
    } else {
        set_error(act, "cannot prepare an injected endpoint for '%s'", unit->name);
        return NX_ERR_INVALID_ARGUMENT;
    }
    act->socket_count++;
    return NX_OK;
}

nx_error nx_activation_prepare(nx_activation *act)
{
    size_t i;

    if (act == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (act->prepared) {
        set_error(act, "activation is already prepared");
        return NX_ERR_CONFLICT;
    }
    if (act->cleanup_pending) {
        set_error(act, "activation cleanup is still pending");
        return NX_ERR_CONFLICT;
    }
    for (i = 0; i < act->unit_count; i++) {
        size_t j;
        size_t total = 0;
        for (j = 0; j < act->unit_count; j++) {
            if (strcmp(act->units[j].service, act->units[i].service) == 0) {
                total += act->units[j].endpoint_count;
            }
        }
        if (total > NX_ACTIVATION_FD_MAX) {
            set_error(act, "too many listeners for service '%s' (max 8 fds)",
                      act->units[i].service);
            return NX_ERR_PARSE;
        }
    }
    if (act->prepared) {
        return NX_OK;
    }
    for (i = 0; i < act->unit_count; i++) {
        const nx_socket_unit *u = &act->units[i];
        size_t j;
        for (j = 0; j < u->endpoint_count; j++) {
            nx_error err = add_runtime(act, i, u, j, &u->endpoints[j]);
            if (err != NX_OK) {
                (void)nx_activation_close(act);
                return err;
            }
        }
    }
    act->prepared = true;
    return NX_OK;
}

const nx_socket_runtime *nx_activation_find(const nx_activation *act, const char *socket_name)
{
    size_t i;

    if (act == NULL || socket_name == NULL) {
        return NULL;
    }
    for (i = 0; i < act->socket_count; i++) {
        if (strcmp(act->sockets[i].name, socket_name) == 0) {
            return &act->sockets[i];
        }
    }
    return NULL;
}

void nx_activation_set_backpressure(nx_activation *act, const char *socket_name, bool full)
{
    size_t i;

    if (act == NULL || socket_name == NULL) {
        return;
    }
    for (i = 0; i < act->socket_count; i++) {
        nx_socket_runtime *rt = &act->sockets[i];
        if (strcmp(rt->name, socket_name) != 0) {
            continue;
        }
        if (full) {
            if (rt->state == NX_SOCKET_STATE_LISTENING) {
                rt->state = NX_SOCKET_STATE_PAUSED;
            }
        } else if (rt->state == NX_SOCKET_STATE_PAUSED) {
            rt->state = NX_SOCKET_STATE_LISTENING;
        }
        return;
    }
}

void nx_activation_rearm(nx_activation *act, const char *service)
{
    size_t i;

    if (act == NULL) {
        return;
    }
    for (i = 0; i < act->socket_count; i++) {
        if (service == NULL || strcmp(act->sockets[i].service, service) == 0) {
            if (act->sockets[i].state == NX_SOCKET_STATE_LISTENING ||
                act->sockets[i].state == NX_SOCKET_STATE_PAUSED) {
                act->sockets[i].armed = true;
            }
        }
    }
}

unsigned nx_activation_bound_port(const nx_activation *act, const char *socket_name)
{
    const nx_socket_runtime *rt = nx_activation_find(act, socket_name);

    return rt == NULL ? 0 : rt->port;
}

nx_error nx_activation_wait(nx_activation *act, unsigned timeout_ms, nx_activation_request *req,
                            bool *ready)
{
    struct pollfd pfds[NX_SOCKET_MAX];
    size_t i;
    int pr;
    int timeout = nx_activation_poll_timeout(timeout_ms);

    if (act == NULL || req == NULL || ready == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(req, 0, sizeof(*req));
    *ready = false;
    if (!act->prepared) {
        set_error(act, "activation is not prepared");
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < act->socket_count; i++) {
        /* PAUSED keeps the kernel queue but never participates in accept.
         * FAILED/STOPPED descriptors are not polled at all. */
        pfds[i].fd = act->sockets[i].state == NX_SOCKET_STATE_LISTENING
                         ? act->sockets[i].fd
                         : -1;
        pfds[i].events = POLLIN;
        pfds[i].revents = 0;
    }
    pr = poll(pfds, (nfds_t)act->socket_count, timeout);
    if (pr < 0) {
        if (errno == EINTR) {
            /* A signal is not a timeout and must not advance activation
             * state. Keep the endpoints armed and let the caller retry. */
            set_error(act, "poll interrupted");
            return NX_OK;
        }
        set_error(act, "poll failed: %s", strerror(errno));
        return NX_ERR_IO;
    }
    if (pr == 0) {
        /* Nothing is readable: any previous request has been drained.
         * PAUSED endpoints stay disarmed so resuming cannot replay a stale
         * queue entry. */
        for (i = 0; i < act->socket_count; i++) {
            if (act->sockets[i].state == NX_SOCKET_STATE_LISTENING) {
                act->sockets[i].armed = true;
            }
        }
        return NX_OK;
    }
    for (i = 0; i < act->socket_count; i++) {
        nx_socket_runtime *rt = &act->sockets[i];
        char message[160];

        if (rt->state != NX_SOCKET_STATE_LISTENING) {
            continue;
        }
        if ((pfds[i].revents & POLLNVAL) != 0) {
            (void)snprintf(message, sizeof(message), "socket '%s' poll reports POLLNVAL", rt->name);
            /* The descriptor is already invalid; drop the number so a later
             * close cannot target a recycled fd. */
            rt->fd = -1;
            nx_socket_fail(act, rt, message);
            return NX_ERR_IO;
        }
        if ((pfds[i].revents & (POLLERR | POLLHUP)) != 0) {
            (void)snprintf(message, sizeof(message), "socket '%s' poll reports error/hangup",
                           rt->name);
            nx_socket_fail(act, rt, message);
            return NX_ERR_IO;
        }
        if ((pfds[i].revents & POLLIN) == 0) {
            rt->armed = true;
            continue;
        }
        if (!rt->armed) {
            continue;
        }
        (void)snprintf(req->service, sizeof(req->service), "%s", rt->service);
        if (rt->accept) {
            int conn = accept4(rt->fd, NULL, NULL, SOCK_CLOEXEC);
            if (conn < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                    return NX_OK;
                }
                (void)snprintf(message, sizeof(message), "accept failed for '%s': %s", rt->name,
                               strerror(errno));
                nx_socket_fail(act, rt, message);
                return NX_ERR_IO;
            }
            req->kind = NX_ACTIVATION_CONNECTION;
            req->layout = rt->layout;
            req->fds[0] = conn;
            req->fd_count = 1;
            req->max_handlers = rt->max_connections;
            (void)snprintf(req->log_dir, sizeof(req->log_dir), "%s", rt->log_dir);
            (void)snprintf(req->names[0], NX_SOCKET_NAME_MAX, "%s", rt->fd_name);
            *ready = true;
            return NX_OK;
        }
        req->kind = NX_ACTIVATION_SERVICE;
        req->layout = NX_FD_LAYOUT_SYSTEMD;
        {
            size_t j;
            for (j = 0; j < act->socket_count; j++) {
                nx_socket_runtime *source = &act->sockets[j];
                int dupfd;
                if (strcmp(source->service, req->service) != 0 ||
                    source->state != NX_SOCKET_STATE_LISTENING || source->fd < 0) {
                    continue;
                }
                if (req->fd_count >= NX_ACTIVATION_FD_MAX) {
                    nx_activation_packet_close(req);
                    set_error(act, "too many socket fds for one service");
                    return NX_ERR_OVERFLOW;
                }
                dupfd = dup(source->fd);
                if (dupfd >= 0 && !set_cloexec(dupfd)) {
                    close(dupfd);
                    dupfd = -1;
                }
                if (dupfd < 0) {
                    nx_activation_packet_close(req);
                    set_error(act, "dup listener failed: %s", strerror(errno));
                    return NX_ERR_IO;
                }
                req->fds[req->fd_count] = dupfd;
                (void)snprintf(req->names[req->fd_count], NX_SOCKET_NAME_MAX, "%s",
                               source->name);
                req->fd_count++;
                source->armed = false;
            }
        }
        *ready = true;
        return NX_OK;
    }
    if (pr > 0) {
        /* Every readable listener is already disarmed. Do not busy-spin: the
         * caller gets one bounded wait, but no duplicate request. */
        (void)poll(NULL, 0, timeout_ms == 0 ? 100 : timeout);
    }
    return NX_OK;
}
