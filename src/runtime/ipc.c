#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "ipc-internal.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <fcntl.h>
#include <stdarg.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static void set_error(nx_ipc_server *ipc, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

static void set_error(nx_ipc_server *ipc, const char *fmt, ...)
{
    va_list args;

    if (ipc == NULL) {
        return;
    }
    va_start(args, fmt);
    (void)vsnprintf(ipc->last_error, sizeof(ipc->last_error), fmt, args);
    va_end(args);
}

bool nx_ipc_appendf(nx_ipc_client *client, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

bool nx_ipc_appendf(nx_ipc_client *client, const char *fmt, ...)
{
    va_list args;
    size_t remaining;
    int needed;

    if (client == NULL || !client->active || client->overrun) {
        return false;
    }
    remaining = NX_IPC_OUT_MAX - client->out_len;
    va_start(args, fmt);
    needed = vsnprintf(client->out + client->out_len, remaining, fmt, args);
    va_end(args);
    if (needed < 0 || (size_t)needed >= remaining) {
        client->overrun = true;
        return false;
    }
    client->out_len += (size_t)needed;
    return true;
}

void nx_ipc_sanitize(char *dst, size_t cap, const char *src)
{
    size_t used = 0;

    while (src != NULL && *src != '\0' && used + 1 < cap) {
        unsigned char ch = (unsigned char)*src++;
        if (ch == '"' || ch == '\\') {
            dst[used++] = '\'';
        } else if (ch < 0x20 || ch == 0x7f) {
            dst[used++] = ' ';
        } else {
            dst[used++] = (char)ch;
        }
    }
    dst[used] = '\0';
}

static void close_client(nx_ipc_server *ipc, nx_ipc_client *client)
{
    if (client == NULL || !client->active) {
        return;
    }
    (void)close(client->fd);
    memset(client, 0, sizeof(*client));
    client->fd = -1;
    (void)ipc;
}

static void flush_client(nx_ipc_server *ipc, nx_ipc_client *client)
{
    while (client->active && client->out_len > 0) {
        ssize_t n = send(client->fd, client->out, client->out_len, MSG_DONTWAIT);

        if (n > 0) {
            memmove(client->out, client->out + n, client->out_len - (size_t)n);
            client->out_len -= (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        }
        close_client(ipc, client);
        return;
    }
    if (client->active && (client->overrun || client->close_after_flush)) {
        close_client(ipc, client);
    }
}

static void read_client(nx_ipc_server *ipc, nx_ipc_client *client)
{
    char chunk[256];
    size_t keep = 0;

    for (;;) {
        ssize_t n = recv(client->fd, chunk, sizeof(chunk), MSG_DONTWAIT);
        size_t i;

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            close_client(ipc, client);
            return;
        }
        if (n == 0) {
            close_client(ipc, client);
            return;
        }
        if (client->in_len + (size_t)n >= NX_IPC_LINE_MAX) {
            (void)nx_ipc_appendf(client, "ERR line-too-long req=0\n");
            client->close_after_flush = true;
            flush_client(ipc, client);
            return;
        }
        memcpy(client->in + client->in_len, chunk, (size_t)n);
        client->in_len += (size_t)n;
        for (i = 0; i < client->in_len; i++) {
            if (client->in[i] == '\n' || client->in[i] == '\r') {
                client->in[i] = '\0';
                nx_ipc_handle_command(ipc, client, client->in);
                if (!client->active) {
                    return;
                }
                if (client->overrun || client->close_after_flush) {
                    /* Once the connection is being torn down, the rest of the
                     * buffered input belongs to it: discard, never execute. */
                    client->in_len = 0;
                    flush_client(ipc, client);
                    return;
                }
                keep = client->in_len - i - 1;
                if (keep > 0) {
                    memcpy(client->in, client->in + i + 1, keep);
                }
                client->in_len = keep;
                i = (size_t)-1;
            }
        }
        if (!client->active) {
            return;
        }
    }
}

static void pump_events(nx_ipc_server *ipc, nx_ipc_client *client)
{
    uint64_t latest = nx_event_bus_latest(ipc->events);
    uint64_t oldest = nx_event_bus_oldest(ipc->events);
    size_t emitted = 0;

    if (!client->subscribed || latest == 0) {
        return;
    }
    if (oldest != 0 && client->last_seq + 1 < oldest) {
        (void)nx_ipc_appendf(client, "EVENT gap from=%" PRIu64 " to=%" PRIu64 " lost=%" PRIu64 "\n",
                      (client->last_seq + 1),
                      (oldest - 1),
                      nx_event_bus_dropped(ipc->events));
        client->last_seq = oldest - 1;
    }
    while (client->last_seq < latest && emitted < 32) {
        nx_event event;
        char message[NX_EVENT_MESSAGE_MAX];
        uint64_t seq = client->last_seq + 1;

        if (!nx_event_bus_find(ipc->events, seq, &event)) {
            client->last_seq = seq;
            client->dropped_events++;
            continue;
        }
        nx_ipc_sanitize(message, sizeof(message), event.message);
        if (!nx_ipc_appendf(client,
                     "EVENT seq=%" PRIu64 " ts=%" PRIu64 " type=%s unit=%s old=%s new=%s phase=%s "
                     "result=%s pid=%d req=%" PRIu64 " msg=\"%s\"\n",
                     event.seq, event.timestamp_ms,
                     nx_event_type_name(event.type), event.unit,
                     nx_service_state_name(event.old_state),
                     nx_service_state_name(event.new_state),
                     nx_service_phase_name(event.phase), nx_error_name(event.result), event.pid,
                     event.request_id, message)) {
            break;
        }
        client->last_seq = seq;
        emitted++;
    }
}

static bool read_peer_credentials(nx_ipc_server *ipc, int fd, uid_t *uid, pid_t *pid)
{
    if (ipc->peercred_reader != NULL) {
        uid_t hook_uid = (uid_t)-1;
        pid_t hook_pid = -1;
        if (ipc->peercred_reader(fd, &hook_uid, &hook_pid) != 0 ||
            hook_uid == (uid_t)-1 || hook_pid <= 0) {
            return false;
        }
        *uid = hook_uid;
        *pid = hook_pid;
        return true;
    }
#ifdef SO_PEERCRED
    {
        struct ucred cred;
        socklen_t len = sizeof(cred);
        memset(&cred, 0, sizeof(cred));
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0 ||
            len != sizeof(cred) || cred.pid <= 0 || cred.uid == (uid_t)-1) {
            return false;
        }
        *uid = cred.uid;
        *pid = cred.pid;
        return true;
    }
#else
    (void)fd;
    (void)uid;
    (void)pid;
    return false;
#endif
}

static void accept_clients(nx_ipc_server *ipc)
{
    for (;;) {
        int fd = accept4(ipc->fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        size_t slot;
        nx_ipc_client *client;
        uid_t peer_uid = (uid_t)-1;
        pid_t peer_pid = -1;

        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return;
            }
            set_error(ipc, "accept failed: %s", strerror(errno));
            return;
        }
        for (slot = 0; slot < NX_IPC_MAX_CLIENTS; slot++) {
            if (!ipc->clients[slot].active) {
                break;
            }
        }
        if (slot == NX_IPC_MAX_CLIENTS) {
            ipc->rejected++;
            (void)close(fd);
            continue;
        }
        client = &ipc->clients[slot];
        memset(client, 0, sizeof(*client));
        client->fd = fd;
        if (!read_peer_credentials(ipc, fd, &peer_uid, &peer_pid) ||
            (peer_uid != geteuid() && peer_uid != 0)) {
            static const char denial[] = "ERR unauthorized req=0\n";
            (void)send(fd, denial, sizeof(denial) - 1, MSG_DONTWAIT);
            (void)close(fd);
            memset(client, 0, sizeof(*client));
            client->fd = -1;
            ipc->rejected++;
            continue;
        }
        client->uid = peer_uid;
        client->pid = peer_pid;
        client->active = true;
        ipc->accepted++;
        (void)nx_ipc_appendf(client, "OK welcome proto=%d version=%d\n", NX_IPC_VERSION,
                      NX_IPC_VERSION);
    }
}

void nx_ipc_init(nx_ipc_server *ipc)
{
    size_t i;

    if (ipc == NULL) {
        return;
    }
    memset(ipc, 0, sizeof(*ipc));
    ipc->fd = -1;
    for (i = 0; i < NX_IPC_MAX_CLIENTS; i++) {
        ipc->clients[i].fd = -1;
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

/* A pathname is only ours to unlink while it still names the inode we bound. */
static bool path_is_ours(const nx_ipc_server *ipc)
{
    struct stat st;

    if (!ipc->path_identity_valid) {
        return false;
    }
    if (lstat(ipc->path, &st) != 0) {
        return false;
    }
    return st.st_dev == ipc->path_dev && st.st_ino == ipc->path_ino;
}

static int unlink_owned_path(nx_ipc_server *ipc)
{
    int rc;

    if (!ipc->path_owned || ipc->path[0] == '\0') {
        return 0;
    }
    if (ipc->path_identity_valid && !path_is_ours(ipc)) {
        /* Somebody replaced the pathname after bind(): it is not our socket
         * node any more, so never unlink it. Just drop our ownership claim. */
        ipc->path_owned = false;
        ipc->path_identity_valid = false;
        return 0;
    }
    rc = ipc->unlink_hook != NULL ? ipc->unlink_hook(ipc->path) : unlink(ipc->path);
    if (rc != 0 && errno != ENOENT) {
        return -1;
    }
    ipc->path_owned = false;
    ipc->path_identity_valid = false;
    ipc->path[0] = '\0';
    return 0;
}

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 13
/* The listener fd is handed to nx_ipc_server and closed by nx_ipc_close();
 * GCC's fd state machine does not model ownership escaping into a struct. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
#endif
nx_error nx_ipc_start(nx_ipc_server *ipc, const char *path, nx_manager *manager,
                      nx_activation *activation, nx_timers *timers, nx_event_bus *events)
{
    struct sockaddr_un addr;
    struct stat st;
    int fd;
    size_t len;

    if (ipc == NULL || path == NULL || manager == NULL || events == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_ipc_init(ipc);
    ipc->manager = manager;
    ipc->activation = activation;
    ipc->timers = timers;
    ipc->events = events;
    len = strlen(path);
    if (len == 0 || len >= NX_IPC_PATH_MAX) {
        set_error(ipc, "control path must be 1..%d bytes", NX_IPC_PATH_MAX - 1);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (lstat(path, &st) == 0) {
        int live;
        if (!S_ISSOCK(st.st_mode)) {
            set_error(ipc, "control path exists and is not a socket: %s", path);
            return NX_ERR_CONFLICT;
        }
        /* Never remove a socket while a live listener still owns it: that
         * would leave the old Manager running with a second listener. */
        live = socket_is_live(path);
        if (live != 0) {
            set_error(ipc, live > 0 ? "control socket already has a live listener: %s"
                                    : "cannot probe existing control socket: %s", path);
            return live > 0 ? NX_ERR_CONFLICT : NX_ERR_IO;
        }
        if (unlink(path) != 0 && errno != ENOENT) {
            set_error(ipc, "cannot remove stale control socket: %s", strerror(errno));
            return NX_ERR_IO;
        }
    } else if (errno != ENOENT) {
        set_error(ipc, "cannot inspect control path: %s", strerror(errno));
        return NX_ERR_IO;
    }
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        set_error(ipc, "socket failed: %s", strerror(errno));
        return NX_ERR_IO;
    }
    {
        int flags = fcntl(fd, F_GETFD);
        int fl = fcntl(fd, F_GETFL);
        if (flags < 0 || fl < 0 || fcntl(fd, F_SETFD, flags | FD_CLOEXEC) != 0 ||
            fcntl(fd, F_SETFL, fl | O_NONBLOCK) != 0) {
            (void)close(fd);
            set_error(ipc, "cannot configure control socket");
            return NX_ERR_IO;
        }
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    ipc->fd = fd;
    (void)snprintf(ipc->path, sizeof(ipc->path), "%s", path);
    /* Ownership is claimed only after bind() succeeds, so a loser of a
     * creation race can never unlink the winner's socket. */
    ipc->path_owned = false;
    ipc->path_identity_valid = false;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        if (errno == EADDRINUSE) {
            /* A concurrent creator won the path. Re-probe: only a dead
             * listener may be replaced, and only once. */
            int live = socket_is_live(path);
            if (live == 0 && unlink(path) == 0 &&
                bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                /* fall through to the accepted-bind path below */
            } else {
                set_error(ipc, "control socket already in use: %s", path);
                (void)close(fd);
                ipc->fd = -1;
                return NX_ERR_CONFLICT;
            }
        } else {
            set_error(ipc, "bind failed: %s", strerror(errno));
            (void)close(fd);
            ipc->fd = -1;
            return NX_ERR_IO;
        }
    }
    ipc->path_owned = true;
    if (lstat(path, &st) == 0 && S_ISSOCK(st.st_mode)) {
        ipc->path_dev = st.st_dev;
        ipc->path_ino = st.st_ino;
        ipc->path_identity_valid = true;
    }
    if (listen(fd, 16) != 0) {
        set_error(ipc, "listen failed: %s", strerror(errno));
        (void)nx_ipc_close(ipc);
        return NX_ERR_IO;
    }
    if (chmod(path, 0600) != 0) {
        set_error(ipc, "cannot secure control socket: %s", strerror(errno));
        (void)nx_ipc_close(ipc);
        return NX_ERR_IO;
    }
    ipc->started = true;
    return NX_OK;
}

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif

nx_error nx_ipc_close(nx_ipc_server *ipc)
{
    size_t i;
    bool failed = false;

    if (ipc == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < NX_IPC_MAX_CLIENTS; i++) {
        if (ipc->clients[i].active) {
            if (close(ipc->clients[i].fd) != 0) {
                failed = true;
            }
        }
        ipc->clients[i].fd = -1;
        ipc->clients[i].active = false;
    }
    if (ipc->fd >= 0) {
        if (close(ipc->fd) != 0) {
            failed = true;
        }
        ipc->fd = -1;
    }
    if (unlink_owned_path(ipc) != 0) {
        failed = true;
    }
    ipc->started = false;
    if (failed) {
        set_error(ipc, "failed to close one or more control-plane resources");
        return NX_ERR_IO;
    }
    return NX_OK;
}

unsigned nx_ipc_poll(nx_ipc_server *ipc, unsigned timeout_ms)
{
    unsigned changed = 0;
    size_t i;
    struct pollfd pfd;

    (void)timeout_ms;
    if (ipc == NULL || !ipc->started || ipc->fd < 0) {
        return 0;
    }
    pfd.fd = ipc->fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN) != 0) {
        accept_clients(ipc);
        changed = 1;
    }
    for (i = 0; i < NX_IPC_MAX_CLIENTS; i++) {
        nx_ipc_client *client = &ipc->clients[i];
        if (!client->active) {
            continue;
        }
        read_client(ipc, client);
        if (!client->active) {
            changed++;
            continue;
        }
        pump_events(ipc, client);
        flush_client(ipc, client);
        changed++;
    }
    return changed;
}

const char *nx_ipc_error(const nx_ipc_server *ipc)
{
    return ipc == NULL ? "" : ipc->last_error;
}
