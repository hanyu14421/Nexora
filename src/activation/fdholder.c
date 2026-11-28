#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define NX_FDHOLDER_CLIENT_TIMEOUT_SEC 2

static uint64_t now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void set_error(nx_fdholder *holder, const char *text)
{
    if (holder != NULL) {
        (void)snprintf(holder->last_error, sizeof(holder->last_error), "%s", text);
    }
}

nx_fdholder_entry *nx_fdh_find_entry(nx_fdholder *holder, const char *id)
{
    size_t i;
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        if (holder->entries[i].used && strcmp(holder->entries[i].id, id) == 0) {
            return &holder->entries[i];
        }
    }
    return NULL;
}

static void expire_entries(nx_fdholder *holder)
{
    uint64_t now = now_ms();
    size_t i;
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        nx_fdholder_entry *e = &holder->entries[i];
        if (e->used && e->expires_ms != 0 && now >= e->expires_ms) {
            close(e->fd);
            memset(e, 0, sizeof(*e));
        }
    }
}

int nx_fdh_decode_deadline(const char *p, uint64_t *expires_ms)
{
    uint64_t sec = 0;
    uint32_t nano = 0;
    uint64_t wall;
    int i;

    for (i = 0; i < 8; i++) {
        sec = (sec << 8) | (unsigned char)p[i];
    }
    for (i = 0; i < 4; i++) {
        nano = (nano << 8) | (unsigned char)p[8 + i];
    }
    if (sec == UINT64_MAX) {
        *expires_ms = 0;
        return 0;
    }
    /* Wire fields come from an authorized but still untrusted client: reject
     * values that would wrap on the millisecond conversion or that name an
     * unrepresentable instant instead of silently rolling over. */
    if (nano >= 1000000000U) {
        return -1;
    }
    if (sec > (UINT64_MAX - 999ULL) / 1000ULL) {
        return -1;
    }
    wall = (uint64_t)time(NULL) * 1000ULL;
    {
        uint64_t deadline = sec * 1000ULL + (uint64_t)nano / 1000000ULL;
        uint64_t delta;

        if (deadline <= wall) {
            return -1;
        }
        delta = deadline - wall;
        {
            uint64_t now = now_ms();
            if (delta > UINT64_MAX - now) {
                return -1;
            }
            *expires_ms = now + delta;
        }
    }
    return 1;
}

void nx_fdh_encode_deadline(uint64_t expires_ms, char out[12])
{
    uint64_t sec = UINT64_MAX;
    uint32_t nano = 0;
    int i;
    if (expires_ms != 0) {
        uint64_t now = now_ms();
        uint64_t remaining = expires_ms > now ? expires_ms - now : 0;
        uint64_t wall = (uint64_t)time(NULL) * 1000ULL + remaining;
        sec = wall / 1000ULL;
        nano = (uint32_t)((wall % 1000ULL) * 1000000ULL);
    }
    for (i = 0; i < 8; i++) {
        out[i] = (char)(sec >> (56 - 8 * i));
    }
    for (i = 0; i < 4; i++) {
        out[8 + i] = (char)(nano >> (24 - 8 * i));
    }
}

static int check_id(const char *id, size_t len)
{
    if (len == 0 || len >= NX_FDHOLDER_ID_MAX) {
        return EINVAL;
    }
    if (memchr(id, '\0', len) != NULL) {
        return EINVAL;
    }
    return 0;
}

/* s6 S command, extended to carry one entry per descriptor in the same frame.
 * All entries are validated before any fd is committed. */
static int handle_store(nx_fdholder *holder, const char *p, size_t len, int fds[], size_t nfds,
                        const nx_fdh_auth *auth)
{
    char ids[NX_FDHOLDER_MAX][NX_FDHOLDER_ID_MAX];
    uint64_t expires[NX_FDHOLDER_MAX];
    size_t count = 0;
    size_t used = 0;
    size_t i;

    if (nfds == 0 || nfds > NX_FDHOLDER_MAX) {
        return EPROTO;
    }
    while (used < len && count < nfds) {
        const char *s = p + used;
        size_t left = len - used;
        size_t idlen;
        int state;
        if (left < 12 + 2) {
            return EPROTO;
        }
        idlen = (unsigned char)s[12];
        if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX || left < 12 + 2 + idlen ||
            s[12 + 1 + idlen] != '\0' || check_id(s + 13, idlen) != 0) {
            return EPROTO;
        }
        state = nx_fdh_decode_deadline(s, &expires[count]);
        if (state < 0) {
            return ETIMEDOUT;
        }
        if (nx_fdh_find_entry(holder, s + 13) != NULL || count >= nfds) {
            return EBUSY;
        }
        for (i = 0; i < count; i++) {
            if (strcmp(ids[i], s + 13) == 0) {
                return EBUSY;
            }
        }
        memcpy(ids[count], s + 13, idlen);
        ids[count][idlen] = '\0';
        if (!nx_fdh_auth_store(auth, ids[count])) {
            return EPERM;
        }
        expires[count] = state == 0 ? 0 : expires[count];
        used += 12 + 2 + idlen;
        count++;
    }
    if (used != len || count != nfds) {
        return EPROTO;
    }
    {
        size_t free_slots = 0;
        for (i = 0; i < NX_FDHOLDER_MAX; i++) {
            if (!holder->entries[i].used) {
                free_slots++;
            }
        }
        if (count > free_slots) {
            return ENFILE;
        }
    }
    for (i = 0; i < count; i++) {
        int rc = nx_fdh_put_entry(holder, ids[i], fds[i], expires[i], false);
        if (rc != 0) {
            return rc;
        }
        fds[i] = -1;
    }
    return 0;
}

int nx_fdh_handle_retrieve(nx_fdholder *holder, int client, const char *p, size_t len,
                           const nx_fdh_auth *auth)
{
    nx_fdholder_entry *e;
    size_t idlen;
    int fd;

    if (len < 4) {
        return EPROTO;
    }
    idlen = (unsigned char)p[1];
    if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX || len != idlen + 3 ||
        p[idlen + 2] != '\0') {
        return EPROTO;
    }
    if (check_id(p + 2, idlen) != 0) {
        return EINVAL;
    }
    if (!nx_fdh_auth_retrieve(auth, p + 2) || (p[0] != 0 && !nx_fdh_auth_store(auth, p + 2))) {
        return EPERM;
    }
    e = nx_fdh_find_entry(holder, p + 2);
    if (e == NULL) {
        return ENOENT;
    }
    fd = e->fd;
    {
        unsigned char ok = 0;

        /* Send first, commit second: a consume request only removes the entry
         * once the descriptor actually reached the client. If the frame never
         * goes out, the holder keeps both the entry and its descriptor, so the
         * FD cannot be lost on a broken connection. */
        if (nx_fdh_frame_send(client, &ok, 1, &fd, 1) != 0) {
            return EIO;
        }
    }
    if (p[0] != 0) {
        close(fd); /* local copy; the client owns the transmitted duplicate */
        e->used = false;
        e->fd = -1;
        memset(e->id, 0, sizeof(e->id));
    }
    return -1;
}

static int handle_delete(nx_fdholder *holder, const char *p, size_t len,
                         const nx_fdh_auth *auth)
{
    nx_fdholder_entry *e;
    size_t idlen;
    if (len < 3) {
        return EPROTO;
    }
    idlen = (unsigned char)p[0];
    if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX || len != idlen + 2 ||
        p[idlen + 1] != '\0') {
        return EPROTO;
    }
    if (!nx_fdh_auth_store(auth, p + 1)) {
        return EPERM;
    }
    e = nx_fdh_find_entry(holder, p + 1);
    if (e == NULL) {
        return ENOENT;
    }
    close(e->fd);
    memset(e, 0, sizeof(*e));
    return 0;
}

static int handle_list(nx_fdholder *holder, int client, const char *p, size_t len,
                       const nx_fdh_auth *auth)
{
    char out[5 + NX_FDHOLDER_MAX * NX_FDHOLDER_ID_MAX];
    size_t used = 5;
    size_t count = 0;
    size_t i;

    (void)p;
    if (!auth->permissive && !auth->can_list) {
        return EPERM;
    }
    if (len != 0) {
        return EPROTO;
    }
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        nx_fdholder_entry *e = &holder->entries[i];
        size_t n;
        if (!e->used) {
            continue;
        }
        n = strlen(e->id) + 1;
        if (used + n > sizeof(out)) {
            return ENOSPC;
        }
        memcpy(out + used, e->id, n);
        used += n;
        count++;
    }
    out[0] = 0;
    out[1] = (char)(count >> 24);
    out[2] = (char)(count >> 16);
    out[3] = (char)(count >> 8);
    out[4] = (char)count;
    return nx_fdh_frame_send(client, out, used, NULL, 0) == 0 ? -1 : EIO;
}

static void serve_client_inner(nx_fdholder *holder, int client)
{
    char payload[NX_FDHOLDER_WIRE_PAYLOAD_MAX];
    size_t len = 0;
    size_t nfds = 0;
    int fds[NX_FDHOLDER_WIRE_FDS_MAX];
    int result;
    size_t i;
    nx_fdh_auth auth;

    expire_entries(holder);
    if (nx_fdh_authorize(holder->rules_enabled ? holder->rules_path : NULL, client, &auth) != 0 ||
        !auth.allowed) {
        nx_fdh_authorize_free(&auth);
        return;
    }
    for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
        fds[i] = -1;
    }
    if (nx_fdh_frame_recv(client, payload, sizeof(payload), &len, fds, &nfds) != 0 || len == 0) {
        nx_fdh_close_fds(fds, nfds);
        nx_fdh_authorize_free(&auth);
        return;
    }
    switch (payload[0]) {
    case 'S':
        result = handle_store(holder, payload + 1, len - 1, fds, nfds, &auth);
        break;
    case 'R':
        result = nfds != 0 ? EPROTO
                           : nx_fdh_handle_retrieve(holder, client, payload + 1, len - 1, &auth);
        break;
    case 'D':
        result = nfds != 0 ? EPROTO
                           : handle_delete(holder, payload + 1, len - 1, &auth);
        break;
    case 'L':
        result = (nfds != 0 || len != 1) ? EPROTO
                                         : handle_list(holder, client, payload + 1, 0, &auth);
        break;
    case '?':
        result = (nfds != 0 || len != 1) ? EPROTO
                                         : nx_fdh_handle_getdump(holder, client, &auth);
        break;
    case '!': {
        unsigned remaining = 0;
        result = nx_fdh_handle_setdump_start(holder, client, &auth, payload + 1, len - 1, nfds,
                                             &remaining);
        nx_fdh_close_fds(fds, nfds);
        if (result >= 0) {
            (void)nx_fdh_reply(client, result);
            nx_fdh_authorize_free(&auth);
            return;
        }
        while (remaining > 0) {
            size_t data_len = 0;
            size_t data_nfds = 0;
            int data_fds[NX_FDHOLDER_WIRE_FDS_MAX];
            for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
                data_fds[i] = -1;
            }
            if (nx_fdh_frame_recv(client, payload, sizeof(payload), &data_len, data_fds,
                                  &data_nfds) != 0) {
                nx_fdh_close_fds(data_fds, data_nfds);
                nx_fdh_authorize_free(&auth);
                return;
            }
            if (data_len == 0 || payload[0] != '.') {
                nx_fdh_close_fds(data_fds, data_nfds);
                nx_fdh_reply(client, EPROTO);
                nx_fdh_authorize_free(&auth);
                return;
            }
            result = nx_fdh_handle_setdump_data(holder, client, payload + 1, data_len - 1,
                                                data_fds, data_nfds, &remaining);
            nx_fdh_close_fds(data_fds, data_nfds);
            if (result >= 0) {
                (void)nx_fdh_reply(client, result);
                nx_fdh_authorize_free(&auth);
                return;
            }
        }
        nx_fdh_authorize_free(&auth);
        return;
    }
    default:
        result = EPROTO;
        break;
    }
    nx_fdh_close_fds(fds, nfds);
    if (result >= 0) {
        (void)nx_fdh_reply(client, result);
    }
    nx_fdh_authorize_free(&auth);
}

void nx_fdholder_init(nx_fdholder *holder)
{
    if (holder == NULL) {
        return;
    }
    memset(holder, 0, sizeof(*holder));
    holder->listen_fd = -1;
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

nx_error nx_fdholder_open_rules(nx_fdholder *holder, const char *path, const char *rules)
{
    struct sockaddr_un addr;
    struct stat st;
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
            set_error(holder, "cannot read CDB rules file");
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    nx_fdholder_init(holder);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        set_error(holder, "cannot create fdholder socket");
        return NX_ERR_IO;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (lstat(path, &st) == 0) {
        int live;
        if (!S_ISSOCK(st.st_mode)) {
            close(fd);
            set_error(holder, "fdholder path exists and is not a socket");
            return NX_ERR_CONFLICT;
        }
        live = socket_is_live(path);
        if (live != 0) {
            close(fd);
            set_error(holder, live > 0 ? "fdholder socket is already active"
                                       : "cannot probe existing fdholder socket");
            return NX_ERR_CONFLICT;
        }
        (void)unlink(path);
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 32) != 0) {
        close(fd);
        set_error(holder, "cannot bind fdholder socket");
        return NX_ERR_IO;
    }
    holder->listen_fd = fd;
    (void)snprintf(holder->path, sizeof(holder->path), "%s", path);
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
    if (holder->listen_fd >= 0) {
        close(holder->listen_fd);
        if (holder->unlink_on_close && holder->path[0] != '\0') {
            (void)unlink(holder->path);
        }
    }
    nx_fdholder_init(holder);
}

static void serve_client(nx_fdholder *holder, int client)
{
    nx_fdh_wire_set_deadline(now_ms() + 2000u);
    serve_client_inner(holder, client);
    nx_fdh_wire_set_deadline(0);
}

nx_error nx_fdholder_step(nx_fdholder *holder, unsigned timeout_ms, bool *served)
{
    struct pollfd pfd;
    int pr;
    int client;

    if (served != NULL) {
        *served = false;
    }
    if (holder == NULL || holder->listen_fd < 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    expire_entries(holder);
    pfd.fd = holder->listen_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    pr = poll(&pfd, 1, (int)timeout_ms);
    if (pr < 0) {
        set_error(holder, "fdholder poll failed");
        return NX_ERR_IO;
    }
    if (pr == 0) {
        return NX_OK;
    }
    client = accept(holder->listen_fd, NULL, NULL);
    if (client >= 0) {
        struct timeval tv = {NX_FDHOLDER_CLIENT_TIMEOUT_SEC, 0};
        if (fcntl(client, F_SETFD, FD_CLOEXEC) != 0 ||
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
            close(client);
            set_error(holder, "fdholder client setup failed");
            return NX_ERR_IO;
        }
    }
    if (client < 0) {
        set_error(holder, "fdholder accept failed");
        return NX_ERR_IO;
    }
    serve_client(holder, client);
    close(client);
    if (served != NULL) {
        *served = true;
    }
    return NX_OK;
}
