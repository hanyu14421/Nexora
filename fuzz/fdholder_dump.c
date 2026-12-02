#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* Client-side getdump protocol boundary over a real socketpair. The harness
 * plays a scripted holder: input selects header counts, chunk shape, short
 * buffers, malformed records and peer-close timing. The production
 * nx_fdh_getdump_io() parser and descriptor cleanup path is exercised;
 * no holder entry is synthesized or mutated. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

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

static void send_header(int fd, unsigned char reply, size_t chunks, size_t total)
{
    char h[9] = {0};

    h[0] = (char)reply;
    h[1] = (char)(chunks >> 24);
    h[2] = (char)(chunks >> 16);
    h[3] = (char)(chunks >> 8);
    h[4] = (char)chunks;
    h[5] = (char)(total >> 24);
    h[6] = (char)(total >> 16);
    h[7] = (char)(total >> 8);
    h[8] = (char)total;
    (void)nx_fdh_frame_send(fd, h, sizeof(h), NULL, 0);
}

/* One data frame with `count` records. Each record has a 12-byte deadline,
 * a one-byte id length and a NUL-terminated id; when with_fds is true a
 * pipe read-end travels with the frame. */
static void send_chunk(int fd, size_t count, bool with_fds, bool malformed)
{
    char payload[NX_FDHOLDER_MAX * (13 + NX_FDHOLDER_ID_MAX)] = {0};
    int pipes[NX_FDHOLDER_MAX][2];
    int fds[NX_FDHOLDER_MAX];
    size_t used = 0;
    size_t nfds = 0;
    size_t i;

    memset(pipes, -1, sizeof(pipes));
    for (i = 0; i < NX_FDHOLDER_MAX; i++) fds[i] = -1;
    for (i = 0; i < count && i < NX_FDHOLDER_MAX; i++) {
        char id[8];
        size_t idlen;

        memset(payload + used, 0, 12);
        if (malformed && i == 0) {
            idlen = 0;
        } else {
            idlen = 1 + (size_t)(i % 3);
        }
        payload[used + 12] = (char)idlen;
        (void)snprintf(id, sizeof(id), "d%zu", i);
        memcpy(payload + used + 13, id, idlen);
        payload[used + 13 + idlen] = '\0';
        used += 14 + idlen;
        if (with_fds) {
            if (pipe(pipes[i]) != 0) {
                break;
            }
            fds[nfds++] = pipes[i][0];
        }
    }
    (void)nx_fdh_frame_send(fd, payload, used, with_fds ? fds : NULL, nfds);
    for (i = 0; i < count && i < NX_FDHOLDER_MAX; i++) {
        if (pipes[i][0] >= 0) {
            (void)close(pipes[i][0]);
            (void)close(pipes[i][1]);
        }
    }
}


/* One chunk with a valid first record and a malformed second record. The
 * second record still arrives with an FD, so cleanup must close the FD that
 * was never transferred to the caller. */
static void send_partial_chunk(int fd)
{
    char payload[29] = {0};
    int p[2];
    int sendfd[1];

    if (pipe(p) != 0) {
        return;
    }
    payload[12] = 1;
    payload[13] = 'a';
    payload[14] = '\0';
    payload[15 + 12] = 0;
    payload[28] = '\0';
    sendfd[0] = p[0];
    (void)nx_fdh_frame_send(fd, payload, sizeof(payload), sendfd, 1);
    (void)close(p[0]);
    (void)close(p[1]);
}

/* A known-good dump used after every failed crafted transaction. */
static int legal_dump(char ids[][NX_FDHOLDER_ID_MAX], int fds[], size_t *count)
{
    int sv[2];
    int p[2];
    int sendfd[1];
    char payload[14 + NX_FDHOLDER_ID_MAX];
    size_t used = 0;
    nx_error err;

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0 || pipe(p) != 0) {
        return -1;
    }
    memset(payload, 0, 12);
    payload[12] = 1;
    payload[13] = 'g';
    payload[14] = '\0';
    used = 15;
    send_header(sv[1], 0, 1, 1);
    sendfd[0] = p[0];
    (void)nx_fdh_frame_send(sv[1], payload, used, sendfd, 1);
    err = nx_fdh_getdump_io(sv[0], ids, fds, 8, count);
    close(p[0]);
    close(p[1]);
    close(sv[0]);
    close(sv[1]);
    return err == NX_OK ? 0 : -1;
}

static void close_dump(char ids[][NX_FDHOLDER_ID_MAX], int fds[], size_t *count)
{
    size_t i;
    (void)ids;
    for (i = 0; i < *count; i++) {
        if (fds[i] >= 0) {
            (void)close(fds[i]);
            fds[i] = -1;
        }
    }
    *count = 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char ids[NX_FDHOLDER_MAX][NX_FDHOLDER_ID_MAX];
    int fds[NX_FDHOLDER_MAX];
    size_t count = 0;
    size_t base_fds;
    size_t cap;
    unsigned mode;
    int sv[2];
    nx_error err;
    size_t i;

    if (size < 2u) {
        return 0;
    }
    base_fds = open_fd_count();
    for (i = 0; i < NX_FDHOLDER_MAX; i++) fds[i] = -1;
    cap = 1u + (size_t)(data[0] % 8u);
    mode = data[1] % 12u;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        return 0;
    }

    switch (mode) {
    case 0: /* legal empty */
        send_header(sv[1], 0, 0, 0);
        break;
    case 1: /* legal one */
        send_header(sv[1], 0, 1, 1);
        send_chunk(sv[1], 1, true, false);
        break;
    case 2: /* total > 0 but no chunk */
        send_header(sv[1], 0, 0, 1);
        break;
    case 3: /* chunk > total, two chunks */
        send_header(sv[1], 0, 2, 1);
        send_chunk(sv[1], 1, true, false);
        send_chunk(sv[1], 1, true, false);
        break;
    case 4: /* declared chunks but one is missing */
        send_header(sv[1], 0, 2, 1);
        send_chunk(sv[1], 1, true, false);
        break;
    case 5: /* one more record than the caller's buffer */
        send_header(sv[1], 0, 1, cap + 1);
        send_chunk(sv[1], cap + 1, true, false);
        break;
    case 6: /* protocol error reply */
        {
            char e = (char)EPERM;
            (void)nx_fdh_frame_send(sv[1], &e, 1, NULL, 0);
        }
        break;
    case 7: /* truncated header, then peer close */
        {
            char h[5] = {0};
            (void)send(sv[1], h, sizeof(h), 0);
        }
        break;
    case 8: /* header then peer close before data */
        send_header(sv[1], 0, 1, 1);
        break;
    case 9: /* malformed record with an advertised fd */
        send_header(sv[1], 0, 1, 1);
        send_chunk(sv[1], 1, true, true);
        break;
    case 10: /* frame length larger than the wire payload cap */
        {
            char h[6] = {0, 0, 0, (char)0xff, 0, 1};
            (void)send(sv[1], h, sizeof(h), 0);
        }
        break;
    case 11: /* valid record followed by malformed record carrying an FD */
        send_header(sv[1], 0, 1, 1);
        send_partial_chunk(sv[1]);
        break;
    }
    if (mode == 4 || mode == 7 || mode == 8) {
        close(sv[1]);
    }
    err = nx_fdh_getdump_io(sv[0], ids, fds, cap, &count);
    if (mode != 4 && mode != 7 && mode != 8) {
        close(sv[1]);
    }
    close(sv[0]);

    if (err == NX_OK) {
        if (mode != 0 && mode != 1) __builtin_trap();
        if (count > cap) __builtin_trap();
        for (i = 0; i < count; i++) {
            struct stat st;
            if (fds[i] < 0) __builtin_trap();
            if (fstat(fds[i], &st) != 0 || !S_ISFIFO(st.st_mode)) {
                __builtin_trap();
            }
        }
        close_dump(ids, fds, &count);
    } else {
        if (mode == 0 || mode == 1) __builtin_trap();
        if (count != 0) __builtin_trap();
        for (i = 0; i < NX_FDHOLDER_MAX; i++) {
            if (fds[i] >= 0) __builtin_trap();
        }
        /* Every failure must leave the parser reusable. */
        if (legal_dump(ids, fds, &count) != 0) __builtin_trap();
        close_dump(ids, fds, &count);
    }
    if (open_fd_count() != base_fds) {
        __builtin_trap();
    }
    return 0;
}
