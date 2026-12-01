#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "activation-poll.h"
#include "socket-internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static nx_socket_accept_hook accept_hook;

void nx_socket_set_accept_hook(nx_socket_accept_hook hook)
{
    accept_hook = hook;
}

static int accept_connection(int fd)
{
    if (accept_hook != NULL) {
        return accept_hook(fd);
    }
    return accept4(fd, NULL, NULL, SOCK_CLOEXEC);
}

static void peer_identity(int fd, char *out, size_t cap)
{
    struct sockaddr_storage ss = {0};
    socklen_t len = sizeof(ss);

    out[0] = '\0';
    if (getpeername(fd, (struct sockaddr *)(void *)&ss, &len) != 0) {
        return;
    }
    if (ss.ss_family == AF_UNIX) {
        struct ucred cred;
        socklen_t cred_len = sizeof(cred);

        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == 0) {
            (void)snprintf(out, cap, "unix:%d:%u:%u", (int)cred.pid, cred.uid, cred.gid);
        }
        return;
    }
    if (ss.ss_family == AF_INET) {
        char address[INET_ADDRSTRLEN];

        if (inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)&ss)->sin_addr, address,
                      sizeof(address)) != NULL) {
            (void)snprintf(out, cap, "inet:%s", address);
        }
        return;
    }
    if (ss.ss_family == AF_INET6) {
        char address[INET6_ADDRSTRLEN];

        if (inet_ntop(AF_INET6, &((struct sockaddr_in6 *)(void *)&ss)->sin6_addr, address,
                      sizeof(address)) != NULL) {
            (void)snprintf(out, cap, "inet6:%s", address);
        }
    }
}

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

nx_error nx_socket_endpoint_request(nx_activation *act, size_t i, nx_activation_request *req,
                                    bool *ready)
{
    nx_socket_runtime *rt;
    char message[160];

    *ready = false;
    if (act == NULL || req == NULL || ready == NULL || i >= act->socket_count) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    rt = &act->sockets[i];
    if (nx_socket_trigger_limit_hit(rt)) {
        (void)snprintf(message, sizeof(message),
                       "trigger limit exceeded for '%s' (%u events in %us)", rt->name,
                       rt->trigger_limit_burst, rt->trigger_limit_interval_sec);
        nx_socket_fail(act, rt, message);
        return NX_ERR_IO;
    }
    req->peer[0] = '\0';
    (void)snprintf(req->service, sizeof(req->service), "%s", rt->service);
    (void)snprintf(req->socket_name, sizeof(req->socket_name), "%s", rt->name);
    req->socket_generation = rt->generation;
    if (rt->accept) {
        int conn = accept_connection(rt->fd);

        if (conn < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                return NX_OK;
            }
            if (errno == EMFILE || errno == ENFILE) {
                /* Transient fd pressure: keep the listener and queue. */
                rt->state = NX_SOCKET_STATE_PAUSED;
                (void)snprintf(rt->pause_reason, sizeof(rt->pause_reason),
                               "accept deferred: %s", strerror(errno));
                (void)snprintf(message, sizeof(message), "accept deferred for '%s': %s",
                               rt->name, strerror(errno));
                set_error(act, "%s", message);
                (void)snprintf(rt->last_error, sizeof(rt->last_error), "%.127s", message);
                nx_socket_event_disable(rt);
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
        req->max_handlers_per_source = rt->max_connections_per_source;
        peer_identity(conn, req->peer, sizeof(req->peer));
        (void)snprintf(req->log_dir, sizeof(req->log_dir), "%s", rt->log_dir);
        (void)snprintf(req->names[0], NX_SOCKET_NAME_MAX, "%s", rt->fd_name);
        if (act->socket_count > 0) {
            act->poll_cursor = (i + 1) % act->socket_count;
        }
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
                /* The earlier listeners were already disarmed for this aborted
                 * handoff; put them back so a later request can still start the
                 * service. */
                nx_activation_rearm(act, rt->service);
                set_error(act, "too many socket fds for one service");
                return NX_ERR_OVERFLOW;
            }
            dupfd = dup(source->fd);
            if (dupfd >= 0 && !nx_socket_set_cloexec(dupfd)) {
                close(dupfd);
                dupfd = -1;
            }
            if (dupfd < 0) {
                nx_activation_packet_close(req);
                nx_activation_rearm(act, rt->service);
                set_error(act, "dup listener failed: %s", strerror(errno));
                return NX_ERR_IO;
            }
            req->fds[req->fd_count] = dupfd;
            (void)snprintf(req->names[req->fd_count], NX_SOCKET_NAME_MAX, "%s", source->name);
            req->fd_count++;
            source->armed = false;
            nx_socket_event_disable(source);
        }
    }
    if (act->socket_count > 0) {
        act->poll_cursor = (i + 1) % act->socket_count;
    }
    *ready = true;
    return NX_OK;
}

nx_error nx_activation_wait(nx_activation *act, unsigned timeout_ms, nx_activation_request *req,
                            bool *ready)
{
    struct pollfd pfds[NX_SOCKET_MAX];
    size_t i;
    size_t start;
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
    start = act->poll_cursor < act->socket_count ? act->poll_cursor : 0;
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
    for (size_t n = 0; n < act->socket_count; n++) {
        nx_socket_runtime *rt;
        char message[160];

        i = start + n;
        if (i >= act->socket_count) {
            i -= act->socket_count;
        }
        rt = &act->sockets[i];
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
        return nx_socket_endpoint_request(act, i, req, ready);
    }
    if (pr > 0) {
        /* Every readable listener is already disarmed. Do not busy-spin: the
         * caller gets one bounded wait, but no duplicate request. */
        (void)poll(NULL, 0, timeout_ms == 0 ? 100 : timeout);
    }
    return NX_OK;
}
