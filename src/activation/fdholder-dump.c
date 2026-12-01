#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static unsigned count_entries(const nx_fdholder *holder)
{
    unsigned n = 0;
    size_t i;
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        if (holder->entries[i].used && !holder->entries[i].leased) {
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
        if (!e->used || e->leased) {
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
    char ids[NX_FDHOLDER_WIRE_FDS_MAX][NX_FDHOLDER_ID_MAX];
    uint64_t expires[NX_FDHOLDER_WIRE_FDS_MAX];
    bool skip[NX_FDHOLDER_WIRE_FDS_MAX];
    size_t count = 0;
    size_t used = 0;
    size_t i;

    if (nfds == 0 || nfds > *remaining || nfds > NX_FDHOLDER_WIRE_FDS_MAX ||
        len < nfds * (12 + 2)) {
        nx_fdh_close_fds(fds, nfds);
        return EPROTO;
    }
    /* Pass 1: validate the whole frame without touching holder state. A bad
     * tail must not leave a half-applied dump behind. */
    while (used < len && count < nfds) {
        const char *s = p + used;
        size_t left = len - used;
        size_t idlen;
        int deadline_state;

        if (left < 12 + 2) {
            nx_fdh_close_fds(fds, nfds);
            return EPROTO;
        }
        idlen = (unsigned char)s[12];
        if (idlen == 0 || idlen >= NX_FDHOLDER_ID_MAX || left < 12 + 2 + idlen ||
            s[12 + 1 + idlen] != '\0' || memchr(s + 13, '\0', idlen) != NULL) {
            nx_fdh_close_fds(fds, nfds);
            return EPROTO;
        }
        memcpy(ids[count], s + 13, idlen);
        ids[count][idlen] = '\0';
        for (i = 0; i < count; i++) {
            if (strcmp(ids[i], ids[count]) == 0) {
                nx_fdh_close_fds(fds, nfds);
                return EBUSY;
            }
        }
        deadline_state = nx_fdh_decode_deadline(s, &expires[count]);
        /* An already expired entry is dropped, not restored (same as STORE). */
        skip[count] = deadline_state < 0;
        if (deadline_state == 0) {
            expires[count] = 0;
        }
        used += 12 + 2 + idlen;
        count++;
    }
    if (used != len || count != nfds) {
        nx_fdh_close_fds(fds, nfds);
        return EPROTO;
    }
    {
        size_t free_slots = 0;
        size_t need = 0;

        for (i = 0; i < NX_FDHOLDER_MAX; i++) {
            if (!holder->entries[i].used) {
                free_slots++;
            }
        }
        for (i = 0; i < count; i++) {
            nx_fdholder_entry *existing;

            if (skip[i]) {
                continue;
            }
            existing = nx_fdh_find_entry(holder, ids[i]);
            if (existing == NULL) {
                need++;
            } else if (existing->leased) {
                /* Replacing a leased entry would invalidate a live client's
                 * confirmation. Reject the whole frame before any commit. */
                nx_fdh_close_fds(fds, nfds);
                return EBUSY;
            }
        }
        if (need > free_slots) {
            nx_fdh_close_fds(fds, nfds);
            return ENFILE;
        }
    }
    /* Pass 2: build the complete post-state off to the side. Nothing can fail
     * after the checks above, so the holder is swapped atomically and never
     * left with only the first half of a dump applied. */
    {
        nx_fdholder_entry next[NX_FDHOLDER_MAX];
        int old_fds[NX_FDHOLDER_MAX];
        size_t old_count = 0;

        memcpy(next, holder->entries, sizeof(next));
        for (i = 0; i < count; i++) {
            nx_fdholder_entry *slot = NULL;
            size_t j;

            if (skip[i]) {
                close(fds[i]);
                fds[i] = -1;
                (*remaining)--;
                continue;
            }
            for (j = 0; j < NX_FDHOLDER_MAX; j++) {
                if (next[j].used && strcmp(next[j].id, ids[i]) == 0) {
                    slot = &next[j];
                    break;
                }
            }
            if (slot == NULL) {
                for (j = 0; j < NX_FDHOLDER_MAX; j++) {
                    if (!next[j].used) {
                        slot = &next[j];
                        break;
                    }
                }
            }
            if (slot == NULL) {
                /* Unreachable after the free-slot check; fail closed without
                 * touching the current holder if the invariant ever breaks. */
                nx_fdh_close_fds(fds, nfds);
                return ENFILE;
            }
            if (slot->used) {
                old_fds[old_count++] = slot->fd;
            }
            memset(slot, 0, sizeof(*slot));
            slot->used = true;
            slot->generation = nx_fdh_next_generation(holder);
            slot->fd = fds[i];
            slot->expires_ms = expires[i];
            size_t idlen = strlen(ids[i]);

            if (idlen >= sizeof(slot->id)) {
                idlen = sizeof(slot->id) - 1u;
            }
            memcpy(slot->id, ids[i], idlen);
            slot->id[idlen] = '\0';
            (*remaining)--;
        }
        for (i = 0; i < old_count; i++) {
            close(old_fds[i]);
        }
        for (i = 0; i < count; i++) {
            fds[i] = -1;
        }
        memcpy(holder->entries, next, sizeof(next));
    }
    if (*remaining > 0) {
        (void)nx_fdh_reply(client, EAGAIN);
    } else {
        (void)nx_fdh_reply(client, 0);
    }
    return -1;
}

void nx_fdh_handle_setdump_command(nx_fdholder *holder, int client, const nx_fdh_auth *auth,
                                   char *payload, size_t cap, size_t len, int fds[],
                                   size_t nfds)
{
    char combined[NX_FDHOLDER_MAX * (12 + 2 + NX_FDHOLDER_ID_MAX)];
    int combined_fds[NX_FDHOLDER_WIRE_FDS_MAX];
    size_t combined_len = 0;
    size_t combined_nfds = 0;
    unsigned remaining = 0;
    unsigned available;
    unsigned i;
    int result;

    for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
        combined_fds[i] = -1;
    }
    result = nx_fdh_handle_setdump_start(holder, client, auth, payload + 1, len - 1, nfds,
                                         &remaining);
    nx_fdh_close_fds(fds, nfds);
    if (result >= 0) {
        (void)nx_fdh_reply(client, result);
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
        if (nx_fdh_frame_recv(client, payload, cap, &data_len, data_fds, &data_nfds) != 0) {
            nx_fdh_close_fds(data_fds, data_nfds);
            nx_fdh_close_fds(combined_fds, combined_nfds);
            (void)nx_fdh_reply(client, EIO);
            return;
        }
        if (data_len == 0 || payload[0] != '.' || data_nfds == 0 ||
            data_nfds > remaining ||
            data_len - 1 > sizeof(combined) - combined_len ||
            data_nfds > NX_FDHOLDER_WIRE_FDS_MAX - combined_nfds) {
            nx_fdh_close_fds(data_fds, data_nfds);
            nx_fdh_close_fds(combined_fds, combined_nfds);
            (void)nx_fdh_reply(client, EPROTO);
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
}
