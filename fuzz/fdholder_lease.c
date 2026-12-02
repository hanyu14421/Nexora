#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Controlled consume-with-ACK state machine over the production retrieve/ACK
 * handlers. The holder is in-process and the clock is injected, so lease TTL
 * transitions are deterministic. Input only selects ids, operation order and
 * clock advances; no entry field is written by the fuzzer. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static uint64_t fake_now;

static uint64_t fake_clock(void)
{
    return fake_now;
}

typedef struct {
    int sv[2];
    int holder_fd;
    int write_fd;
    int client_fd;
    uint32_t token;
    bool leased;
} slot;

static void close_client(slot *s);

static size_t open_fd_count(void)
{
    size_t count = 0;
    int fd;

    for (fd = 0; fd < 1024; fd++) {
        if (fcntl(fd, F_GETFD) >= 0) {
            count++;
        }
    }
    return count;
}

/* Returns 0 on lease, 1 on a clean production rejection, -1 on an I/O fault
 * that must be treated as a harness failure. */
static int try_lease(nx_fdholder *holder, slot *s, const char *id)
{
    nx_fdh_auth auth = {.permissive = true};
    char payload[NX_FDHOLDER_ID_MAX + 3];
    char reply[16];
    size_t len = strlen(id);
    size_t rlen = 0;
    size_t nfds = 0;
    int fds[1] = {-1};
    int r;

    payload[0] = 2;
    payload[1] = (char)len;
    memcpy(payload + 2, id, len);
    payload[2 + len] = '\0';
    r = nx_fdh_handle_retrieve(holder, s->sv[0], payload, 3 + len, &auth);
    if (r == EBUSY || r == ENOENT) {
        return 1; /* no frame was sent */
    }
    if (r != -1) {
        return 1; /* clean errno reply */
    }
    if (nx_fdh_frame_recv(s->sv[1], reply, sizeof(reply), &rlen, fds, &nfds) != 0 ||
        rlen != 5 || reply[0] != 0 || nfds != 1 || fds[0] < 0) {
        nx_fdh_close_fds(fds, nfds);
        return -1;
    }
    close_client(s); /* a rolled-back lease may be re-leased */
    s->client_fd = fds[0];
    s->token = ((uint32_t)(unsigned char)reply[1] << 24) |
               ((uint32_t)(unsigned char)reply[2] << 16) |
               ((uint32_t)(unsigned char)reply[3] << 8) |
               (uint32_t)(unsigned char)reply[4];
    s->leased = true;
    return 0;
}

static void close_client(slot *s)
{
    if (s->client_fd >= 0) {
        (void)close(s->client_fd);
        s->client_fd = -1;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_fdholder holder;
    nx_fdh_auth auth = {.permissive = true};
    slot slots[4];
    size_t nslots;
    size_t i;
    size_t ops;
    size_t pos = 3;
    size_t base_fds;
    bool drained_checked = false;

    if (size < 3u) {
        return 0;
    }
    base_fds = open_fd_count();
    fake_now = 1000;
    nx_fdholder_init(&holder);
    nx_fdh_set_clock(&holder, fake_clock);
    nslots = 1u + (size_t)(data[0] % 4u);
    memset(slots, 0, sizeof(slots));
    for (i = 0; i < nslots; i++) {
        int p[2];
        char id[4];

        slots[i].sv[0] = slots[i].sv[1] = slots[i].holder_fd = -1;
        slots[i].write_fd = slots[i].client_fd = -1;
        if (pipe(p) != 0) {
            goto cleanup;
        }
        slots[i].holder_fd = p[0];
        slots[i].write_fd = p[1];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, slots[i].sv) != 0) {
            goto cleanup;
        }
        (void)snprintf(id, sizeof(id), "e%u", (unsigned)i);
        if (nx_fdh_put_entry(&holder, id, p[0], data[1] ? fake_now + 1000u : 0, false) != 0) {
            (void)close(p[0]);
            (void)close(p[1]);
            slots[i].holder_fd = slots[i].write_fd = -1;
            goto cleanup;
        }
    }

    ops = 4u + (size_t)(data[2] % 24u);
    for (i = 0; i < ops; i++, pos++) {
        unsigned char op = data[pos < size ? pos : size - 1u];
        size_t idx = (pos + 1u < size ? data[pos + 1u] : (size_t)data[0]) % nslots;
        char id[4];

        (void)snprintf(id, sizeof(id), "e%u", (unsigned)idx);
        switch (op % 9u) {
        case 0:
            (void)try_lease(&holder, &slots[idx], id);
            break;
        case 1:
            /* Duplicate retrieve while leased must be rejected without a
             * second descriptor or a state change. */
            (void)try_lease(&holder, &slots[idx], id);
            {
                nx_fdholder_entry *e = nx_fdh_find_entry(&holder, id);
                if (e != NULL && e->leased && e->lease_token == 0)
                    __builtin_trap();
            }
            break;
        case 2: {
            char ack[4];
            uint32_t token = (pos + 2u < size) ? data[pos + 2u] : slots[idx].token;
            ack[0] = (char)(token >> 24);
            ack[1] = (char)(token >> 16);
            ack[2] = (char)(token >> 8);
            ack[3] = (char)token;
            (void)nx_fdh_handle_ack(&holder, ack, sizeof(ack));
            if (token == slots[idx].token) {
                slots[idx].leased = false;
            }
            break;
        }
        case 3:
            /* Wrong identity: a token belonging to no live lease must not
             * commit the target (or any other entry). */
            {
                nx_fdholder_entry *target = nx_fdh_find_entry(&holder, id);
            if (target != NULL && target->leased) {
                char ack[4];
                uint32_t token = slots[idx].token;
                size_t z;
                bool in_use = true;

                while (in_use) {
                    in_use = false;
                    token++;
                    for (z = 0; z < nslots; z++) {
                        if (slots[z].leased && slots[z].token == token)
                            in_use = true;
                    }
                }
                ack[0] = (char)(token >> 24);
                ack[1] = (char)(token >> 16);
                ack[2] = (char)(token >> 8);
                ack[3] = (char)token;
                if (nx_fdh_handle_ack(&holder, ack, sizeof(ack)) == 0)
                    __builtin_trap();
                target = nx_fdh_find_entry(&holder, id);
                if (target == NULL || !target->leased)
                    __builtin_trap();
            }
            }
            break;
        case 4:
            fake_now += (uint64_t)(data[(pos + 3u) % size] % 120u) * 1000u;
            break;
        case 5:
            nx_fdh_expire_entries(&holder);
            {
                size_t z;
                for (z = 0; z < nslots; z++) {
                    char eid[4];
                    nx_fdholder_entry *e;
                    (void)snprintf(eid, sizeof(eid), "e%u", (unsigned)z);
                    e = nx_fdh_find_entry(&holder, eid);
                    if (e != NULL && e->leased && e->lease_token == 0)
                        __builtin_trap();
                }
            }
            break;
        case 6:
            close_client(&slots[idx]); /* receiver closes; lease remains */
            break;
        case 7:
            holder.listen_fd = -1; /* drained listener */
            (void)nx_fdholder_drained(&holder);
            drained_checked = true;
            break;
        default:
            /* A peek retrieve is allowed only when not leased. */
            {
                nx_fdholder_entry *e = nx_fdh_find_entry(&holder, id);
            if (e == NULL || !e->leased) {
                char payload[8];
                char reply[16];
                size_t rlen = 0;
                size_t nfds = 0;
                int fds[1] = {-1};
                size_t len = strlen(id);

                payload[0] = 0;
                payload[1] = (char)len;
                memcpy(payload + 2, id, len);
                payload[2 + len] = '\0';
                if (nx_fdh_handle_retrieve(&holder, slots[idx].sv[0], payload, 3 + len,
                                           &auth) == -1) {
                    if (nx_fdh_frame_recv(slots[idx].sv[1], reply, sizeof(reply), &rlen, fds,
                                          &nfds) != 0 || rlen != 1 || reply[0] != 0) {
                        nx_fdh_close_fds(fds, nfds);
                        __builtin_trap();
                    }
                    nx_fdh_close_fds(fds, nfds);
                }
            }
            }
            break;
        }
    }

    if (!drained_checked && holder.listen_fd >= 0) {
        holder.listen_fd = -1;
    }
    nx_fdholder_close(&holder);

cleanup:
    for (i = 0; i < nslots; i++) {
        close_client(&slots[i]);
        if (slots[i].sv[0] >= 0) (void)close(slots[i].sv[0]);
        if (slots[i].sv[1] >= 0) (void)close(slots[i].sv[1]);
        if (slots[i].write_fd >= 0) (void)close(slots[i].write_fd);
    }
    if (open_fd_count() != base_fds) {
        __builtin_trap();
    }
    return 0;
}
