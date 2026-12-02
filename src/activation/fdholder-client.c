#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static nx_error map_reply(unsigned char e)
{
    switch (e) {
    case 0:
        return NX_OK;
    case EPERM:
    case EACCES:
        return NX_ERR_PERMISSION;
    case ENOENT:
        return NX_ERR_NOT_FOUND;
    case EBUSY:
    case EEXIST:
        return NX_ERR_CONFLICT;
    case ENFILE:
    case ENOSPC:
    case EOVERFLOW:
        return NX_ERR_OVERFLOW;
    case ETIMEDOUT:
        return NX_ERR_TIMEOUT;
    default:
        return NX_ERR_IO;
    }
}

static int connect_holder(const char *path)
{
    struct sockaddr_un addr;
    int fd;

    if (path == NULL || strlen(path) >= sizeof(addr.sun_path)) {
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void deadline_bytes(char out[12], uint64_t ttl_ms)
{
    uint64_t sec = UINT64_MAX;
    uint32_t nano = 0;
    int i;
    if (ttl_ms > 0) {
        uint64_t wall = (uint64_t)time(NULL) * 1000ULL + ttl_ms;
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

nx_error nx_fdholder_store(const char *path, const char *id, int fd, uint64_t ttl_ms)
{
    const char *ids[1] = {id};
    int fds[1] = {fd};
    return nx_fdholder_store_many(path, ids, fds, 1, ttl_ms);
}

nx_error nx_fdholder_store_many(const char *path, const char *const ids[], const int fds[],
                                size_t count, uint64_t ttl_ms)
{
    char payload[NX_FDHOLDER_WIRE_PAYLOAD_MAX];
    char reply[8];
    char deadline[12];
    size_t used = 0;
    size_t rlen = 0;
    size_t nfds = 0;
    int recv_fds[1] = {-1};
    size_t i;
    int sock;

    if (path == NULL || ids == NULL || fds == NULL || count == 0 ||
        count > NX_FDHOLDER_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    payload[used++] = 'S';
    deadline_bytes(deadline, ttl_ms);
    for (i = 0; i < count; i++) {
        size_t idlen;
        if (ids[i] == NULL) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        idlen = strlen(ids[i]);
        if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX || fds[i] < 0) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (used + 12 + 2 + idlen > sizeof(payload)) {
            return NX_ERR_OVERFLOW;
        }
        memcpy(payload + used, deadline, 12);
        payload[used + 12] = (char)idlen;
        memcpy(payload + used + 13, ids[i], idlen);
        payload[used + 13 + idlen] = '\0';
        used += 14 + idlen;
    }
    sock = connect_holder(path);
    if (sock < 0) {
        return NX_ERR_IO;
    }
    if (nx_fdh_frame_send(sock, payload, used, fds, count) != 0 ||
        nx_fdh_frame_recv(sock, reply, sizeof(reply), &rlen, recv_fds, &nfds) != 0 ||
        rlen < 1) {
        close(sock);
        nx_fdh_close_fds(recv_fds, nfds);
        return NX_ERR_IO;
    }
    close(sock);
    nx_fdh_close_fds(recv_fds, nfds);
    return map_reply((unsigned char)reply[0]);
}

nx_error nx_fdholder_retrieve(const char *path, const char *id, bool consume, int *out_fd)
{
    char payload[NX_FDHOLDER_ID_MAX + 4];
    char reply[8];
    size_t idlen;
    size_t rlen = 0;
    size_t nfds = 0;
    int fds[1] = {-1};
    int sock;

    if (path == NULL || id == NULL || out_fd == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    idlen = strlen(id);
    if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    payload[0] = 'R';
    /* consume uses mode 2: the holder keeps a lease until this client confirms
     * that it actually received the descriptor. */
    payload[1] = consume ? 2 : 0;
    payload[2] = (char)idlen;
    memcpy(payload + 3, id, idlen);
    payload[3 + idlen] = '\0';
    sock = connect_holder(path);
    if (sock < 0) {
        return NX_ERR_IO;
    }
    if (nx_fdh_frame_send(sock, payload, 4 + idlen, NULL, 0) != 0 ||
        nx_fdh_frame_recv(sock, reply, sizeof(reply), &rlen, fds, &nfds) != 0 || rlen < 1) {
        close(sock);
        nx_fdh_close_fds(fds, nfds);
        return NX_ERR_IO;
    }
    if (reply[0] != 0) {
        close(sock);
        nx_fdh_close_fds(fds, nfds);
        return map_reply((unsigned char)reply[0]);
    }
    if (nfds != 1 || fds[0] < 0) {
        close(sock);
        nx_fdh_close_fds(fds, nfds);
        return NX_ERR_IO;
    }
    if (consume) {
        char ack[5];
        char confirm[8];
        size_t clen = 0;
        size_t cn = 0;
        int cfds[1] = {-1};

        if (rlen < 5) {
            close(sock);
            nx_fdh_close_fds(fds, nfds);
            return NX_ERR_IO;
        }
        ack[0] = 'A';
        memcpy(ack + 1, reply + 1, 4);
        /* Once recvmsg() delivered the descriptor, it is the client's FD and
         * must never be discarded because the ACK reply got lost: the holder
         * may already have committed the token. An unconfirmed lease expires
         * back into visibility (at-least-once), so returning the FD here is
         * safe and is the only outcome that cannot lose the only descriptor. */
        const bool acked =
            nx_fdh_frame_send(sock, ack, sizeof(ack), NULL, 0) == 0 &&
            nx_fdh_frame_recv(sock, confirm, sizeof(confirm), &clen, cfds, &cn) == 0 &&
            clen >= 1 && confirm[0] == 0;
        nx_fdh_close_fds(cfds, cn);
        if (!acked) {
            close(sock);
            *out_fd = fds[0];
            return NX_OK;
        }
    }
    close(sock);
    *out_fd = fds[0];
    return NX_OK;
}

nx_error nx_fdholder_delete(const char *path, const char *id)
{
    char payload[NX_FDHOLDER_ID_MAX + 2];
    char reply[8];
    size_t idlen;
    size_t rlen = 0;
    size_t nfds = 0;
    int fds[1] = {-1};
    int sock;

    if (path == NULL || id == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    idlen = strlen(id);
    if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    payload[0] = 'D';
    payload[1] = (char)idlen;
    memcpy(payload + 2, id, idlen);
    payload[2 + idlen] = '\0';
    sock = connect_holder(path);
    if (sock < 0) {
        return NX_ERR_IO;
    }
    if (nx_fdh_frame_send(sock, payload, 3 + idlen, NULL, 0) != 0 ||
        nx_fdh_frame_recv(sock, reply, sizeof(reply), &rlen, fds, &nfds) != 0 || rlen < 1) {
        close(sock);
        nx_fdh_close_fds(fds, nfds);
        return NX_ERR_IO;
    }
    close(sock);
    nx_fdh_close_fds(fds, nfds);
    return map_reply((unsigned char)reply[0]);
}

nx_error nx_fdholder_list(const char *path, char ids[][NX_FDHOLDER_ID_MAX], size_t cap,
                          size_t *count)
{
    char reply[NX_FDHOLDER_WIRE_PAYLOAD_MAX];
    size_t rlen = 0;
    size_t nfds = 0;
    size_t total;
    size_t used = 5;
    size_t i;
    int fds[1] = {-1};
    int sock;

    if (path == NULL || ids == NULL || count == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *count = 0;
    sock = connect_holder(path);
    if (sock < 0) {
        return NX_ERR_IO;
    }
    {
        char payload[1] = {'L'};
        if (nx_fdh_frame_send(sock, payload, 1, NULL, 0) != 0 ||
            nx_fdh_frame_recv(sock, reply, sizeof(reply), &rlen, fds, &nfds) != 0 ||
            rlen < 1) {
            close(sock);
            nx_fdh_close_fds(fds, nfds);
            return NX_ERR_IO;
        }
    }
    if (reply[0] != 0) {
        close(sock);
        nx_fdh_close_fds(fds, nfds);
        return map_reply((unsigned char)reply[0]);
    }
    if (rlen < 5) {
        close(sock);
        return NX_ERR_IO;
    }
    total = ((size_t)(unsigned char)reply[1] << 24) |
            ((size_t)(unsigned char)reply[2] << 16) |
            ((size_t)(unsigned char)reply[3] << 8) | (size_t)(unsigned char)reply[4];
    for (i = 0; i < total && i < cap && used < rlen; i++) {
        size_t n = strlen(reply + used);
        if (n == 0 || used + n + 1 > rlen) {
            break;
        }
        (void)snprintf(ids[i], NX_FDHOLDER_ID_MAX, "%s", reply + used);
        used += n + 1;
        (*count)++;
    }
    close(sock);
    return NX_OK;
}

nx_error nx_fdh_getdump_io(int sock, char ids[][NX_FDHOLDER_ID_MAX], int fds[],
                            size_t cap, size_t *count)
{
    char header[9];
    char payload[NX_FDHOLDER_WIRE_PAYLOAD_MAX];
    size_t rlen = 0;
    size_t nfds = 0;
    size_t chunk_count;
    size_t total;
    size_t seen = 0;
    int malformed = 0;
    size_t chunk;
    size_t i;
    int recv_fds[NX_FDHOLDER_WIRE_FDS_MAX];

    if (sock < 0 || ids == NULL || fds == NULL || count == NULL || cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    *count = 0;
    {
        char cmd = '?';
        if (nx_fdh_frame_send(sock, &cmd, 1, NULL, 0) != 0 ||
            nx_fdh_frame_recv(sock, header, sizeof(header), &rlen, recv_fds, &nfds) != 0 ||
            rlen < 1) {
            nx_fdh_close_fds(recv_fds, nfds);
            return NX_ERR_IO;
        }
    }
    if (header[0] != 0) {
        nx_fdh_close_fds(recv_fds, nfds);
        return map_reply((unsigned char)header[0]);
    }
    if (rlen != sizeof(header)) {
        nx_fdh_close_fds(recv_fds, nfds);
        return NX_ERR_IO;
    }
    chunk_count = ((size_t)(unsigned char)header[1] << 24) |
                  ((size_t)(unsigned char)header[2] << 16) |
                  ((size_t)(unsigned char)header[3] << 8) | (size_t)(unsigned char)header[4];
    total = ((size_t)(unsigned char)header[5] << 24) |
            ((size_t)(unsigned char)header[6] << 16) |
            ((size_t)(unsigned char)header[7] << 8) | (size_t)(unsigned char)header[8];
    if (chunk_count > NX_FDHOLDER_WIRE_FDS_MAX || total > NX_FDHOLDER_WIRE_FDS_MAX) {
        return NX_ERR_IO;
    }
    for (chunk = 0; chunk < chunk_count; chunk++) {
        size_t used = 0;
        for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
            recv_fds[i] = -1;
        }
        if (nx_fdh_frame_recv(sock, payload, sizeof(payload), &rlen, recv_fds, &nfds) != 0) {
            nx_fdh_close_fds(recv_fds, nfds);
            return NX_ERR_IO;
        }
        for (i = 0; i < nfds; i++) {
            size_t idlen;
            if (used + 12 + 2 > rlen) {
                break;
            }
            idlen = (unsigned char)payload[used + 12];
            if (idlen == 0 || used + 14 + idlen > rlen ||
                payload[used + 13 + idlen] != '\0') {
                break;
            }
            if (seen < cap) {
                memcpy(ids[seen], payload + used + 13, idlen);
                ids[seen][idlen] = '\0';
                fds[seen] = recv_fds[i];
                recv_fds[i] = -1;
            }
            seen++;
            used += 14 + idlen;
        }
        nx_fdh_close_fds(recv_fds, nfds);
        if (used != rlen || i != nfds) {
            malformed = 1;
            break;
        }
    }
    if (malformed) {
        for (i = 0; i < seen; i++) {
            if (fds[i] >= 0) {
                close(fds[i]);
                fds[i] = -1;
            }
        }
        return NX_ERR_IO;
    }
    if (seen > cap) {
        for (i = 0; i < cap; i++) {
            if (fds[i] >= 0) {
                close(fds[i]);
                fds[i] = -1;
            }
        }
        return NX_ERR_OVERFLOW;
    }
    if (seen != total) {
        for (i = 0; i < seen; i++) {
            if (fds[i] >= 0) {
                close(fds[i]);
                fds[i] = -1;
            }
        }
        return NX_ERR_IO;
    }
    *count = seen;
    return NX_OK;
}

nx_error nx_fdholder_getdump(const char *path, char ids[][NX_FDHOLDER_ID_MAX], int fds[],
                             size_t cap, size_t *count)
{
    int sock;
    nx_error err;

    if (path == NULL || ids == NULL || fds == NULL || count == NULL || cap == 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    sock = connect_holder(path);
    if (sock < 0) {
        return NX_ERR_IO;
    }
    err = nx_fdh_getdump_io(sock, ids, fds, cap, count);
    close(sock);
    return err;
}

nx_error nx_fdholder_setdump(const char *path, const char *const ids[], const int fds[],
                             size_t count)
{
    char payload[NX_FDHOLDER_WIRE_PAYLOAD_MAX];
    char reply[8];
    size_t used = 0;
    size_t rlen = 0;
    size_t nfds = 0;
    size_t i;
    int recv_fds[1] = {-1};
    int sock;

    if (path == NULL || ids == NULL || fds == NULL || count == 0 ||
        count > NX_FDHOLDER_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    payload[used++] = '!';
    payload[used++] = (char)(count >> 24);
    payload[used++] = (char)(count >> 16);
    payload[used++] = (char)(count >> 8);
    payload[used++] = (char)count;
    sock = connect_holder(path);
    if (sock < 0) {
        return NX_ERR_IO;
    }
    if (nx_fdh_frame_send(sock, payload, used, NULL, 0) != 0 ||
        nx_fdh_frame_recv(sock, reply, sizeof(reply), &rlen, recv_fds, &nfds) != 0 ||
        rlen < 1) {
        close(sock);
        nx_fdh_close_fds(recv_fds, nfds);
        return NX_ERR_IO;
    }
    if (reply[0] != 0) {
        close(sock);
        nx_fdh_close_fds(recv_fds, nfds);
        return map_reply((unsigned char)reply[0]);
    }
    if (rlen < 5) {
        close(sock);
        return NX_ERR_IO;
    }
    payload[0] = '.';
    used = 1;
    {
        char deadline[12];
        deadline_bytes(deadline, 0);
        for (i = 0; i < count; i++) {
            size_t idlen;
            if (ids[i] == NULL) {
                close(sock);
                return NX_ERR_INVALID_ARGUMENT;
            }
            idlen = strlen(ids[i]);
            if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX || fds[i] < 0) {
                close(sock);
                return NX_ERR_INVALID_ARGUMENT;
            }
            if (used + 14 + idlen > sizeof(payload)) {
                close(sock);
                return NX_ERR_OVERFLOW;
            }
            memcpy(payload + used, deadline, 12);
            payload[used + 12] = (char)idlen;
            memcpy(payload + used + 13, ids[i], idlen);
            payload[used + 13 + idlen] = '\0';
            used += 14 + idlen;
        }
    }
    if (nx_fdh_frame_send(sock, payload, used, fds, count) != 0 ||
        nx_fdh_frame_recv(sock, reply, sizeof(reply), &rlen, recv_fds, &nfds) != 0 ||
        rlen < 1) {
        close(sock);
        nx_fdh_close_fds(recv_fds, nfds);
        return NX_ERR_IO;
    }
    close(sock);
    nx_fdh_close_fds(recv_fds, nfds);
    return map_reply((unsigned char)reply[0]);
}
