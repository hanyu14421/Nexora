#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

static unsigned count_entries(const nx_fdholder *holder)
{
    unsigned n = 0;
    size_t i;
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        if (holder->entries[i].used) {
            n++;
        }
    }
    return n;
}

int nx_fdh_handle_getdump(nx_fdholder *holder, int client, const nx_fdh_auth *auth)
{
    unsigned char head[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    char payload[NX_FDHOLDER_MAX * (12 + 1 + NX_FDHOLDER_ID_MAX)];
    int fds[NX_FDHOLDER_MAX];
    size_t used = 0;
    size_t nfds = 0;
    size_t i;

    if (!auth->permissive && !auth->can_getdump) {
        return EPERM;
    }
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        nx_fdholder_entry *e = &holder->entries[i];
        size_t n;
        if (!e->used) {
            continue;
        }
        nx_fdh_encode_deadline(e->expires_ms, payload + used);
        n = strlen(e->id) + 1;
        payload[used + 12] = (char)(n - 1);
        memcpy(payload + used + 13, e->id, n);
        used += 13 + n;
        fds[nfds++] = e->fd;
    }
    {
        uint32_t chunks = nfds > 0 ? 1 : 0;
        uint32_t total = (uint32_t)nfds;
        head[1] = (unsigned char)(chunks >> 24);
        head[2] = (unsigned char)(chunks >> 16);
        head[3] = (unsigned char)(chunks >> 8);
        head[4] = (unsigned char)chunks;
        head[5] = (unsigned char)(total >> 24);
        head[6] = (unsigned char)(total >> 16);
        head[7] = (unsigned char)(total >> 8);
        head[8] = (unsigned char)total;
    }
    if (nx_fdh_frame_send(client, head, sizeof(head), NULL, 0) != 0) {
        return EIO;
    }
    if (nfds == 0) {
        return -1;
    }
    if (nx_fdh_frame_send(client, payload, used, fds, nfds) != 0) {
        return EIO;
    }
    return -1;
}

int nx_fdh_handle_setdump_start(nx_fdholder *holder, int client, const nx_fdh_auth *auth,
                                const char *p, size_t len, size_t nfds, unsigned *remaining)
{
    unsigned char head[5] = {0, 0, 0, 0, 0};
    uint32_t count = 0;
    int i;

    if (!auth->permissive && !auth->can_setdump) {
        return EPERM;
    }
    if (len != 4 || nfds != 0) {
        return EPROTO;
    }
    for (i = 0; i < 4; i++) {
        count = (count << 8) | (unsigned char)p[i];
    }
    if (count > NX_FDHOLDER_MAX || count_entries(holder) + count > NX_FDHOLDER_MAX) {
        return ENFILE;
    }
    {
        uint32_t chunks = count > 0 ? 1 : 0;
        head[1] = (unsigned char)(chunks >> 24);
        head[2] = (unsigned char)(chunks >> 16);
        head[3] = (unsigned char)(chunks >> 8);
        head[4] = (unsigned char)chunks;
    }
    if (nx_fdh_frame_send(client, head, sizeof(head), NULL, 0) != 0) {
        return EIO;
    }
    *remaining = count;
    return -1;
}

int nx_fdh_handle_setdump_data(nx_fdholder *holder, int client, const char *p, size_t len,
                               int fds[], size_t nfds, unsigned *remaining)
{
    size_t i;
    size_t used = 0;

    if (nfds == 0 || nfds > *remaining || len < nfds * (12 + 2)) {
        nx_fdh_close_fds(fds, nfds);
        return EPROTO;
    }
    for (i = 0; i < nfds; i++) {
        const char *s = p + used;
        size_t left = len - used;
        size_t idlen;
        uint64_t expires_ms;
        char id[NX_FDHOLDER_ID_MAX];
        int deadline_state;
        int rc;

        if (left < 12 + 2) {
            nx_fdh_close_fds(fds, nfds);
            return EPROTO;
        }
        idlen = (unsigned char)s[12];
        if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX || left < 12 + 2 + idlen ||
            s[12 + 1 + idlen] != '\0') {
            nx_fdh_close_fds(fds, nfds);
            return EPROTO;
        }
        memcpy(id, s + 13, idlen);
        id[idlen] = '\0';
        deadline_state = nx_fdh_decode_deadline(s, &expires_ms);
        used += 12 + 2 + idlen;
        if (deadline_state < 0) {
            close(fds[i]);
            fds[i] = -1;
            (*remaining)--;
            continue;
        }
        rc = nx_fdh_put_entry(holder, id, fds[i], deadline_state == 0 ? 0 : expires_ms, true);
        if (rc != 0) {
            nx_fdh_close_fds(fds, nfds);
            return rc;
        }
        fds[i] = -1;
        (*remaining)--;
    }
    if (used != len) {
        nx_fdh_close_fds(fds, nfds);
        return EPROTO;
    }
    if (*remaining > 0) {
        (void)nx_fdh_reply(client, EAGAIN);
    } else {
        (void)nx_fdh_reply(client, 0);
    }
    return -1;
}
