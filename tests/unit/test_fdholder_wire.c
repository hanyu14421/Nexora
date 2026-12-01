#define _POSIX_C_SOURCE 200809L

#include "../harness.h"
#include "fdholder-internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <stdint.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    int count = 0;
    struct dirent *e;

    if (d == NULL) {
        return -1;
    }
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] != '.') {
            count++;
        }
    }
    closedir(d);
    return count - 1; /* the directory fd itself */
}

static int raw_send_header(int sock, unsigned char header[6], size_t bytes, int fd,
                           size_t nfds, unsigned declared)
{
    struct msghdr msg;
    struct iovec iov;
    union {
        struct cmsghdr align;
        unsigned char buf[CMSG_SPACE(20 * sizeof(int))];
    } control;
    struct cmsghdr *cmsg;
    int sendfds[20];
    ssize_t sent;
    size_t i;

    header[4] = (unsigned char)(declared >> 8);
    header[5] = (unsigned char)declared;
    memset(&msg, 0, sizeof(msg));
    memset(&control, 0, sizeof(control));
    iov.iov_base = header;
    iov.iov_len = bytes;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    for (i = 0; i < nfds; i++) {
        sendfds[i] = dup(fd);
    }
    if (nfds > 0) {
        msg.msg_control = control.buf;
        msg.msg_controllen = CMSG_SPACE(nfds * sizeof(int));
        cmsg = CMSG_FIRSTHDR(&msg);
        if (cmsg == NULL) {
            size_t j;
            for (j = 0; j < nfds; j++) close(sendfds[j]);
            return -1;
        }
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(nfds * sizeof(int));
        for (i = 0; i < nfds; i++) {
            memcpy((unsigned char *)CMSG_DATA(cmsg) + i * sizeof(int), &sendfds[i],
                   sizeof(int));
        }
    }
    sent = sendmsg(sock, &msg, MSG_NOSIGNAL);
    for (i = 0; i < nfds; i++) {
        close(sendfds[i]);
    }
    return (int)sent;
}

/* Sends a SCM_RIGHTS control message whose cmsg_len carries no descriptor
 * bytes while the header declares one fd. The parser must reject the count
 * mismatch rather than treating the empty control as a valid zero-fd frame. */
static int raw_send_empty_rights(int sock, unsigned char header[6], unsigned declared)
{
    struct msghdr msg;
    struct iovec iov;
    union {
        struct cmsghdr align;
        unsigned char buf[CMSG_SPACE(sizeof(int))];
    } control;
    struct cmsghdr *cmsg;

    header[4] = (unsigned char)(declared >> 8);
    header[5] = (unsigned char)declared;
    memset(&msg, 0, sizeof(msg));
    memset(&control, 0, sizeof(control));
    iov.iov_base = header;
    iov.iov_len = 6;
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control.buf;
    msg.msg_controllen = CMSG_LEN(0);
    cmsg = CMSG_FIRSTHDR(&msg);
    if (cmsg == NULL) {
        return -1;
    }
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(0);
    return (int)sendmsg(sock, &msg, MSG_NOSIGNAL);
}

static void nx_test_empty_scm_rights_rejected(void)
{
    int sv[2];
    unsigned char header[6] = {0, 0, 0, 0, 0, 1};
    int fds[1] = {-1};
    size_t nfds = 0;
    size_t len = 7;

    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    {
        int sent = raw_send_empty_rights(sv[0], header, 1);
        NX_CHECK_INT(sent, 6);
        if (sent != 6) {
            /* The frame never became readable; do not block the suite. */
            close(sv[0]);
            close(sv[1]);
            return;
        }
    }
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], NULL, 0, &len, fds, &nfds), -1);
    NX_CHECK_INT(nfds, 0);
    close(sv[0]);
    close(sv[1]);
}

static void nx_test_frame_roundtrip(void)
{
    int sv[2];
    int pipefd[2];
    char payload[256];
    char got[256];
    size_t len = 0;
    size_t nfds = 0;
    int fds[2] = {-1, -1};

    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE_INT(pipe(pipefd), 0);
    memset(payload, 'x', sizeof(payload));
    NX_CHECK_INT(nx_fdh_frame_send(sv[0], payload, sizeof(payload), &pipefd[0], 1), 0);
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], got, sizeof(got), &len, fds, &nfds), 0);
    NX_CHECK_INT(len, sizeof(payload));
    NX_CHECK(memcmp(payload, got, sizeof(payload)) == 0);
    NX_CHECK_INT(nfds, 1);
    NX_CHECK(fds[0] >= 0);
    nx_fdh_close_fds(fds, nfds);
    close(pipefd[0]);
    close(pipefd[1]);
    close(sv[0]);
    close(sv[1]);
}

static void nx_test_short_header_closes_fd(void)
{
    int sv[2];
    int pipefd[2];
    unsigned char header[6] = {0, 0, 0, 0, 0, 0};
    int fds[16];
    size_t nfds = 0;
    size_t got_len = 0;
    int before;
    size_t i;

    for (i = 0; i < 16; i++) fds[i] = -1;
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE_INT(pipe(pipefd), 0);
    before = count_fds();
    NX_CHECK_INT(raw_send_header(sv[0], header, 3, pipefd[0], 1, 1), 3);
    close(sv[0]);
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], NULL, 0, &got_len, fds, &nfds), -1);
    NX_CHECK(count_fds() <= before);
    NX_CHECK_INT(fds[0], -1);
    close(sv[1]);
    close(pipefd[0]);
    close(pipefd[1]);
    NX_CHECK_INT(nfds, 0);
}

static void nx_test_header_count_mismatch(void)
{
    int sv[2];
    int pipefd[2];
    unsigned char header[6] = {0, 0, 0, 0, 0, 0};
    int fds[16];
    size_t nfds = 0;
    size_t got_len = 0;
    int before;
    size_t i;

    for (i = 0; i < 16; i++) fds[i] = -1;
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE_INT(pipe(pipefd), 0);
    before = count_fds();
    NX_CHECK_INT(raw_send_header(sv[0], header, 6, pipefd[0], 1, 2), 6);
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], NULL, 0, &got_len, fds, &nfds), -1);
    NX_CHECK_INT(count_fds(), before);
    NX_CHECK_INT(fds[0], -1);
    close(sv[0]);
    close(sv[1]);
    close(pipefd[0]);
    close(pipefd[1]);
    NX_CHECK_INT(nfds, 0);
}

static void nx_test_no_deadline_blocks(void)
{
    int sv[2];
    int pipefd[2];
    char *payload;
    pid_t child;
    struct timespec cpu_start;
    struct timespec cpu_end;
    long cpu_ms;

    payload = malloc(4096);
    NX_CHECK(payload != NULL);
    if (payload == NULL) return;
    memset(payload, 'b', 4096);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE_INT(pipe(pipefd), 0);
    {
        int small = 1024;
        (void)setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
    }
    child = fork();
    if (child == 0) {
        char got[4096];
        size_t len = 0;
        size_t nfds = 0;
        int fds[1] = {-1};
        struct timespec ts = {0, 200 * 1000 * 1000};
        int ok;
        close(sv[0]);
        (void)nanosleep(&ts, NULL);
        ok = nx_fdh_frame_recv(sv[1], got, sizeof(got), &len, fds, &nfds);
        _exit(ok == 0 && len == 4096 ? 0 : 1);
    }
    close(sv[1]);
    NX_CHECK(child > 0);
    (void)clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu_start);
    NX_CHECK_INT(nx_fdh_frame_send(sv[0], payload, 4096, &pipefd[0], 1), 0);
    (void)clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu_end);
    cpu_ms = (cpu_end.tv_sec - cpu_start.tv_sec) * 1000 +
             (cpu_end.tv_nsec - cpu_start.tv_nsec) / 1000000;
    close(sv[0]);
    waitpid(child, &child, 0);
    NX_CHECK_INT(WEXITSTATUS(child), 0);
    NX_CHECK(cpu_ms < 100);
    close(pipefd[0]);
    close(pipefd[1]);
    free(payload);
}

static void nx_test_short_send_loop(void)
{
    int sv[2];
    char *payload;
    int pipefd[2];
    pid_t child;

    payload = malloc(4096);
    NX_CHECK(payload != NULL);
    if (payload == NULL) return;
    memset(payload, 's', 4096);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE_INT(pipe(pipefd), 0);
    {
        int small = 1024;
        (void)setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
    }
    child = fork();
    if (child == 0) {
        char got[4096];
        size_t len = 0;
        size_t nfds = 0;
        int fds[1] = {-1};
        int ok;
        close(sv[0]);
        ok = nx_fdh_frame_recv(sv[1], got, sizeof(got), &len, fds, &nfds);
        _exit(ok == 0 && len == 4096 ? 0 : 1);
    }
    close(sv[1]);
    NX_CHECK(child > 0);
    NX_CHECK_INT(nx_fdh_frame_send(sv[0], payload, 4096, &pipefd[0], 1), 0);
    close(sv[0]);
    waitpid(child, &child, 0);
    NX_CHECK_INT(WEXITSTATUS(child), 0);
    close(pipefd[0]);
    close(pipefd[1]);
    free(payload);
}


static void nx_test_fd_count_boundaries(void)
{
    int sv[2];
    int pipefd[2];
    int many[NX_FDHOLDER_WIRE_FDS_MAX];
    int fds[NX_FDHOLDER_WIRE_FDS_MAX];
    size_t nfds = 0;
    size_t len = 1;
    size_t i;
    int before;

    for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
        many[i] = -1;
        fds[i] = -1;
    }
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE_INT(pipe(pipefd), 0);
    for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
        many[i] = pipefd[0];
    }
    NX_CHECK_INT(nx_fdh_frame_send(sv[0], NULL, 0, many, NX_FDHOLDER_WIRE_FDS_MAX), 0);
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], NULL, 0, &len, fds, &nfds), 0);
    NX_CHECK_INT(nfds, NX_FDHOLDER_WIRE_FDS_MAX);
    NX_CHECK_INT(len, 0);
    for (i = 0; i < nfds; i++) {
        NX_CHECK(fds[i] >= 0);
    }
    nx_fdh_close_fds(fds, nfds);

    /* One descriptor beyond the wire cap must be closed, not silently
     * truncated into a frame that claims to carry all of them. */
    before = count_fds();
    {
        unsigned char header[6] = {0, 0, 0, 0, 0, 0};
        NX_CHECK_INT(raw_send_header(sv[0], header, 6, pipefd[0],
                                     NX_FDHOLDER_WIRE_FDS_MAX + 1,
                                     NX_FDHOLDER_WIRE_FDS_MAX + 1), 6);
        NX_CHECK_INT(nx_fdh_frame_recv(sv[1], NULL, 0, &len, fds, &nfds), -1);
    }
    NX_CHECK(count_fds() <= before);
    NX_CHECK_INT(nfds, 0);
    close(sv[0]);
    close(sv[1]);
    close(pipefd[0]);
    close(pipefd[1]);
}

static void nx_test_entry_id_boundaries(void)
{
    nx_fdholder holder;
    int pipefd[2];
    char maxid[NX_FDHOLDER_ID_MAX];
    char longid[NX_FDHOLDER_ID_MAX + 1];
    char raw[NX_FDHOLDER_ID_MAX];

    memset(&holder, 0, sizeof(holder));
    NX_REQUIRE_INT(pipe(pipefd), 0);
    memset(maxid, 'a', NX_FDHOLDER_ID_MAX - 1);
    maxid[NX_FDHOLDER_ID_MAX - 1] = '\0';
    NX_CHECK_INT(nx_fdh_put_entry(&holder, maxid, pipefd[0], 0, false), 0);
    NX_CHECK_INT(strlen(holder.entries[0].id), NX_FDHOLDER_ID_MAX - 1);
    NX_CHECK(strcmp(holder.entries[0].id, maxid) == 0);
    close(holder.entries[0].fd);
    close(pipefd[1]);

    memset(&holder, 0, sizeof(holder));
    NX_REQUIRE_INT(pipe(pipefd), 0);
    memset(longid, 'b', NX_FDHOLDER_ID_MAX);
    longid[NX_FDHOLDER_ID_MAX] = '\0';
    NX_CHECK_INT(nx_fdh_put_entry(&holder, longid, pipefd[0], 0, false), EINVAL);
    NX_CHECK_INT(nx_fdh_put_entry_n(&holder, longid, NX_FDHOLDER_ID_MAX, pipefd[0],
                                    0, false), EINVAL);
    close(pipefd[0]);
    close(pipefd[1]);

    memset(&holder, 0, sizeof(holder));
    NX_REQUIRE_INT(pipe(pipefd), 0);
    memset(raw, 'c', sizeof(raw));
    NX_CHECK_INT(nx_fdh_put_entry_n(&holder, raw, sizeof(raw), pipefd[0], 0,
                                    false), EINVAL);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, raw, pipefd[0], 0, false), EINVAL);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "", pipefd[0], 0, false), EINVAL);
    close(pipefd[0]);
    close(pipefd[1]);

    /* Embedded NUL with an explicit length must be rejected before lookup or
     * replacement, leaving an existing entry byte-for-byte untouched. */
    memset(&holder, 0, sizeof(holder));
    NX_REQUIRE_INT(pipe(pipefd), 0);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "keep", pipefd[0], 123, false), 0);
    {
        const char nulid[4] = {'a', 'b', '\0', 'c'};
        int rejectfd[2];
        int keepfd = holder.entries[0].fd;
        nx_fdholder before = holder;
        size_t i;

        NX_REQUIRE_INT(pipe(rejectfd), 0);
        NX_CHECK_INT(nx_fdh_put_entry_n(&holder, nulid, 4, rejectfd[0], 0, true), EINVAL);
        NX_CHECK(memcmp(&holder, &before, sizeof(holder)) == 0);
        NX_CHECK(holder.entries[0].used);
        NX_CHECK_STR(holder.entries[0].id, "keep");
        NX_CHECK_INT(holder.entries[0].fd, keepfd);
        NX_CHECK_INT(holder.entries[0].expires_ms, 123);
        NX_CHECK_INT(fcntl(keepfd, F_GETFD), 0);
        for (i = 1; i < NX_FDHOLDER_MAX; i++) {
            NX_CHECK(!holder.entries[i].used);
        }
        close(rejectfd[0]);
        close(rejectfd[1]);
    }
    close(holder.entries[0].fd);
    close(pipefd[1]);
}

static void nx_test_write_deadline_backpressure(void)
{
    int sv[2];
    char *payload;
    int rcvbuf = 1024;
    struct timespec start;
    struct timespec end;
    long elapsed_ms;
    int rc;

    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_CHECK_INT(setsockopt(sv[1], SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf)), 0);
    payload = malloc(8 * 1024 * 1024);
    NX_CHECK(payload != NULL);
    if (payload == NULL) {
        close(sv[0]);
        close(sv[1]);
        return;
    }
    memset(payload, 'x', 8 * 1024 * 1024);
    nx_fdh_wire_set_deadline(0);
    (void)clock_gettime(CLOCK_MONOTONIC, &start);
    nx_fdh_wire_set_deadline((uint64_t)start.tv_sec * 1000ULL +
                             (uint64_t)start.tv_nsec / 1000000ULL + 1000u);
    rc = nx_fdh_wire_send_all(sv[0], payload, 8 * 1024 * 1024);
    (void)clock_gettime(CLOCK_MONOTONIC, &end);
    nx_fdh_wire_set_deadline(0);
    elapsed_ms = (long)(end.tv_sec - start.tv_sec) * 1000 +
                 (end.tv_nsec - start.tv_nsec) / 1000000;
    NX_CHECK_INT(rc, -1);
    NX_CHECK(elapsed_ms >= 700);
    NX_CHECK(elapsed_ms < 2500);
    free(payload);
    close(sv[0]);
    close(sv[1]);
}

static void pack_deadline(char out[12], uint64_t sec, uint32_t nano)
{
    int i;

    for (i = 0; i < 8; i++) {
        out[i] = (char)(sec >> (56 - 8 * i));
    }
    for (i = 0; i < 4; i++) {
        out[8 + i] = (char)(nano >> (24 - 8 * i));
    }
}

/* Wire deadlines come from an authorized but still untrusted client: invalid
 * nanoseconds and values that would wrap on ms conversion must be rejected
 * instead of silently decoding to a bogus instant. */
static void nx_test_deadline_wire_bounds(void)
{
    char buf[12];
    uint64_t expires = 0;
    uint64_t now_sec = (uint64_t)time(NULL);

    pack_deadline(buf, UINT64_MAX, 0);
    NX_CHECK_INT(nx_fdh_decode_deadline(buf, &expires), 0);
    NX_CHECK_INT(expires, 0);

    pack_deadline(buf, now_sec + 60, 1000000000U);
    NX_CHECK_INT(nx_fdh_decode_deadline(buf, &expires), -1);

    pack_deadline(buf, now_sec + 60, 999999999U);
    NX_CHECK_INT(nx_fdh_decode_deadline(buf, &expires), 1);
    NX_CHECK(expires != 0);

    pack_deadline(buf, UINT64_MAX - 1, 0);
    NX_CHECK_INT(nx_fdh_decode_deadline(buf, &expires), -1);

    pack_deadline(buf, now_sec - 1, 0);
    NX_CHECK_INT(nx_fdh_decode_deadline(buf, &expires), -1);
}

/* A SETDUMP frame is validated as a whole before anything is committed: a
 * corrupted tail must not leave earlier entries restored. */
static void nx_test_setdump_frame_is_atomic(void)
{
    nx_fdholder holder;
    char payload[64];
    int fds[2];
    unsigned remaining = 2;
    int p1[2];
    int p2[2];

    memset(&holder, 0, sizeof(holder));
    NX_REQUIRE(pipe(p1) == 0);
    NX_REQUIRE(pipe(p2) == 0);
    fds[0] = p1[0];
    fds[1] = p2[0];

    pack_deadline(payload, UINT64_MAX, 0);
    payload[12] = 1;
    payload[13] = 'a';
    payload[14] = '\0';
    /* second entry: id length 5 but the frame ends right there */
    pack_deadline(payload + 15, UINT64_MAX, 0);
    payload[15 + 12] = 5;
    payload[15 + 13] = 'b';
    payload[15 + 14] = '\0';
    payload[15 + 15] = '\0';
    payload[15 + 16] = '\0';

    NX_CHECK_INT(nx_fdh_handle_setdump_data(&holder, -1, payload, 15 + 2, fds, 2, &remaining),
                 EPROTO);
    NX_CHECK(nx_fdh_find_entry(&holder, "a") == NULL);
    NX_CHECK(nx_fdh_find_entry(&holder, "b") == NULL);
    close(p1[0]);
    close(p1[1]);
    close(p2[0]);
    close(p2[1]);
}

/* SETDUMP spans multiple frames: a malformed later frame must not commit the
 * descriptor accumulated by an earlier frame. */
static void nx_test_setdump_multi_frame_is_atomic(void)
{
    nx_fdholder holder;
    nx_fdh_auth auth;
    char cmd[4096] = {'!', 0, 0, 0, 2};
    char entry[64];
    char bad[1] = {'.'};
    char reply[64];
    size_t rlen = 0;
    size_t nfds = 0;
    int rfds[16];
    int sv[2];
    int p[2];
    int dfd;
    unsigned i;

    for (i = 0; i < 16; i++) rfds[i] = -1;
    nx_fdholder_init(&holder);
    memset(&auth, 0, sizeof(auth));
    auth.permissive = true;
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE(pipe(p) == 0);
    dfd = p[0];

    pack_deadline(entry, UINT64_MAX, 0);
    entry[12] = 1;
    entry[13] = 'a';
    entry[14] = '\0';
    NX_REQUIRE_INT(nx_fdh_frame_send(sv[1], entry, 15, &dfd, 1), 0);
    NX_REQUIRE_INT(nx_fdh_frame_send(sv[1], bad, sizeof(bad), NULL, 0), 0);

    nx_fdh_handle_setdump_command(&holder, sv[0], &auth, cmd, sizeof(cmd),
                                  5, NULL, 0);
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], reply, sizeof(reply), &rlen, rfds, &nfds), 0);
    NX_CHECK_INT(rlen, 5);
    NX_CHECK_INT(reply[0], 0);
    nx_fdh_close_fds(rfds, nfds);
    for (i = 0; i < 16; i++) rfds[i] = -1;
    nfds = 0;
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], reply, sizeof(reply), &rlen, rfds, &nfds), 0);
    NX_CHECK_INT((unsigned char)reply[0], EPROTO);
    NX_CHECK(nx_fdh_find_entry(&holder, "a") == NULL);

    nx_fdh_close_fds(rfds, nfds);
    close(sv[0]);
    close(sv[1]);
    close(p[0]);
    close(p[1]);
}

/* A consume RETRIEVE only removes the entry after the descriptor actually
 * reached the client. If the frame cannot be sent, the holder keeps both the
 * entry and its descriptor. */
static void nx_test_consume_retrieve_failure_keeps_fd(void)
{
    nx_fdholder holder;
    nx_fdh_auth auth;
    char payload[4];
    int sv[2];
    int data[2];
    int entry_fd;

    memset(&holder, 0, sizeof(holder));
    memset(&auth, 0, sizeof(auth));
    auth.permissive = true;
    NX_REQUIRE(pipe(data) == 0);
    entry_fd = data[0];
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "x", entry_fd, 0, false), 0);

    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    close(sv[1]); /* peer is gone: sendmsg() will fail */
    payload[0] = '1';
    payload[1] = 1;
    payload[2] = 'x';
    payload[3] = '\0';

    NX_CHECK_INT(nx_fdh_handle_retrieve(&holder, sv[0], payload, 4, &auth), EIO);
    NX_CHECK(nx_fdh_find_entry(&holder, "x") != NULL);
    NX_CHECK(fcntl(entry_fd, F_GETFD) >= 0); /* descriptor was not closed */
    close(sv[0]);
    close(data[1]);
}


int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_frame_roundtrip);
    NX_RUN(nx_test_empty_scm_rights_rejected);
    NX_RUN(nx_test_short_header_closes_fd);
    NX_RUN(nx_test_header_count_mismatch);
    NX_RUN(nx_test_no_deadline_blocks);
    NX_RUN(nx_test_short_send_loop);
    NX_RUN(nx_test_fd_count_boundaries);
    NX_RUN(nx_test_entry_id_boundaries);
    NX_RUN(nx_test_write_deadline_backpressure);
    NX_RUN(nx_test_deadline_wire_bounds);
    NX_RUN(nx_test_setdump_frame_is_atomic);
    NX_RUN(nx_test_setdump_multi_frame_is_atomic);
    NX_RUN(nx_test_consume_retrieve_failure_keeps_fd);
    NX_TEST_END();
}
