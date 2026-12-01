#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"
#include "activation-poll.h"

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

void nx_fdh_expire_entries(nx_fdholder *holder)
{
    uint64_t now = now_ms();
    size_t i;
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        nx_fdholder_entry *e = &holder->entries[i];
        if (!e->used) {
            continue;
        }
        /* An unacknowledged consume lease expiring is a rollback, not a
         * deletion: the descriptor stays owned by the holder and becomes
         * visible again to future retrieve/list requests. */
        if (e->leased && e->lease_ms != 0 && now >= e->lease_ms) {
            e->leased = false;
            e->lease_token = 0;
            e->lease_ms = 0;
        }
        if (e->expires_ms != 0 && now >= e->expires_ms) {
            close(e->fd);
            memset(e, 0, sizeof(*e));
        }
    }
}

#define NX_FDHOLDER_LEASE_MS 60000ULL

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
        if (delta > NX_FDHOLDER_TTL_MAX_MS) {
            return -1;
        }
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
    if (e->leased) {
        return EBUSY;
    }
    if (p[0] == 2) {
        /* Consume with confirmation. The entry stays owned (and hidden from
         * list/getdump/retrieve) until the client ACKs the token it received
         * together with the descriptor. sendmsg only proves the frame entered
         * the socket queue, not that the peer called recvmsg, so delivery is
         * not committed on send success. */
        unsigned char out[5];
        uint32_t token;

        /* Never wrap a 32-bit token: a reused token could collide with an old
         * lease and make a stale ACK look valid. At exhaustion the holder
         * fails closed instead of issuing an ambiguous token. */
        if (holder->lease_seq == UINT32_MAX) {
            return EOVERFLOW;
        }
        token = ++holder->lease_seq;
        out[0] = 0;
        out[1] = (unsigned char)(token >> 24);
        out[2] = (unsigned char)(token >> 16);
        out[3] = (unsigned char)(token >> 8);
        out[4] = (unsigned char)token;
        if (nx_fdh_frame_send(client, out, sizeof(out), &e->fd, 1) != 0) {
            return EIO;
        }
        e->leased = true;
        e->lease_token = token;
        e->lease_ms = now_ms() + NX_FDHOLDER_LEASE_MS;
        return -1;
    }
    fd = e->fd;
    {
        unsigned char ok = 0;

        /* Non-ACK consume/peek. Send first: if the frame never goes out the
         * holder keeps both the entry and its descriptor. On send success the
         * consume point is "queued to the peer socket" (see docs). */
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

int nx_fdh_handle_ack(nx_fdholder *holder, const char *p, size_t len)
{
    uint32_t token;
    size_t i;

    if (holder == NULL || p == NULL || len != 4) {
        return EPROTO;
    }
    token = ((uint32_t)(unsigned char)p[0] << 24) | ((uint32_t)(unsigned char)p[1] << 16) |
            ((uint32_t)(unsigned char)p[2] << 8) | (uint32_t)(unsigned char)p[3];
    if (token == 0) {
        return EPROTO;
    }
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        nx_fdholder_entry *e = &holder->entries[i];
        if (e->used && e->leased && e->lease_token == token) {
            close(e->fd);
            memset(e, 0, sizeof(*e));
            return 0;
        }
    }
    /* Unknown or already expired lease: the client must not treat this as a
     * successful commit. */
    return ENOENT;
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
    if (e->leased) {
        return EBUSY; /* a pending consume lease must be resolved first */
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
        if (!e->used || e->leased) {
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

    nx_fdh_expire_entries(holder);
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
        if (nfds != 0) {
            result = EPROTO;
            break;
        }
        result = nx_fdh_handle_retrieve(holder, client, payload + 1, len - 1, &auth);
        if (result == -1 && payload[1] == 2) {
            /* Consume-with-confirmation keeps the connection open for exactly
             * one ACK frame; a missing/mismatched ACK leaves the lease to
             * expire instead of silently dropping the descriptor. */
            int afds[NX_FDHOLDER_WIRE_FDS_MAX];
            size_t alen = 0;
            size_t anfds = 0;
            for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
                afds[i] = -1;
            }
            if (nx_fdh_frame_recv(client, payload, sizeof(payload), &alen, afds, &anfds) != 0) {
                nx_fdh_close_fds(afds, anfds);
                nx_fdh_authorize_free(&auth);
                return;
            }
            nx_fdh_close_fds(afds, anfds);
            if (alen < 2 || payload[0] != 'A' || anfds != 0) {
                result = EPROTO;
            } else {
                result = nx_fdh_handle_ack(holder, payload + 1, alen - 1);
            }
        }
        break;
    case 'A':
        result = nfds != 0 ? EPROTO : nx_fdh_handle_ack(holder, payload + 1, len - 1);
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
        /* SETDUMP is one transaction across every data frame: descriptors are
         * accumulated (and validated) here, then applied with a single
         * nx_fdh_handle_setdump_data call. A broken later frame must not leave
         * the first frame committed in the holder. */
        char combined[NX_FDHOLDER_MAX * (12 + 2 + NX_FDHOLDER_ID_MAX)];
        int combined_fds[NX_FDHOLDER_WIRE_FDS_MAX];
        size_t combined_len = 0;
        size_t combined_nfds = 0;
        unsigned remaining = 0;
        unsigned available;

        for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
            combined_fds[i] = -1;
        }
        result = nx_fdh_handle_setdump_start(holder, client, &auth, payload + 1, len - 1, nfds,
                                             &remaining);
        nx_fdh_close_fds(fds, nfds);
        if (result >= 0) {
            (void)nx_fdh_reply(client, result);
            nx_fdh_authorize_free(&auth);
            return;
        }
        available = remaining;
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
                nx_fdh_close_fds(combined_fds, combined_nfds);
                (void)nx_fdh_reply(client, EIO);
                nx_fdh_authorize_free(&auth);
                return;
            }
            if (data_len == 0 || payload[0] != '.' || data_nfds == 0 ||
                data_nfds > remaining ||
                data_len - 1 > sizeof(combined) - combined_len ||
                data_nfds > NX_FDHOLDER_WIRE_FDS_MAX - combined_nfds) {
                nx_fdh_close_fds(data_fds, data_nfds);
                nx_fdh_close_fds(combined_fds, combined_nfds);
                (void)nx_fdh_reply(client, EPROTO);
                nx_fdh_authorize_free(&auth);
                return;
            }
            memcpy(combined + combined_len, payload + 1, data_len - 1);
            combined_len += data_len - 1;
            for (i = 0; i < data_nfds; i++) {
                combined_fds[combined_nfds++] = data_fds[i];
                data_fds[i] = -1;
            }
            nx_fdh_close_fds(data_fds, data_nfds);
            remaining -= (unsigned)data_nfds;
        }
        if (combined_nfds == 0) {
            result = 0;
        } else {
            result = nx_fdh_handle_setdump_data(holder, client, combined, combined_len,
                                                combined_fds, combined_nfds, &available);
        }
        nx_fdh_close_fds(combined_fds, combined_nfds);
        if (result >= 0) {
            (void)nx_fdh_reply(client, result);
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
    holder->dir_fd = -1;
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
    nx_fdh_expire_entries(holder);
    pfd.fd = holder->listen_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    pr = poll(&pfd, 1, nx_activation_poll_timeout(timeout_ms));
    if (pr < 0) {
        if (errno == EINTR) {
            set_error(holder, "fdholder poll interrupted");
            return NX_OK;
        }
        set_error(holder, "fdholder poll failed");
        return NX_ERR_IO;
    }
    if (pr == 0) {
        return NX_OK;
    }
    client = accept4(holder->listen_fd, NULL, NULL, SOCK_CLOEXEC);
    if (client >= 0) {
        struct timeval tv = {NX_FDHOLDER_CLIENT_TIMEOUT_SEC, 0};
        if (setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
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
