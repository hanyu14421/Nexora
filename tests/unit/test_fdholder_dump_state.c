#define _POSIX_C_SOURCE 200809L

#include "../harness.h"
#include "fdholder-internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    size_t count;
    char ids[NX_FDHOLDER_MAX][NX_FDHOLDER_ID_MAX];
    int fds[NX_FDHOLDER_MAX];
} dump_view;

static void dump_view_close(dump_view *v)
{
    size_t i;
    for (i = 0; i < v->count; i++) {
        if (v->fds[i] >= 0) {
            close(v->fds[i]);
            v->fds[i] = -1;
        }
    }
    v->count = 0;
}

/* Reads one production getdump response: 9-byte header then, when count > 0,
 * one data frame carrying every non-leased descriptor. */
static void read_dump(nx_fdholder *holder, int sv[2], dump_view *out)
{
    nx_fdh_auth auth = {.permissive = true};
    char header[16];
    char payload[NX_FDHOLDER_WIRE_PAYLOAD_MAX];
    size_t rlen = 0;
    size_t nfds = 0;
    int fds[NX_FDHOLDER_WIRE_FDS_MAX];
    size_t total;
    size_t used = 0;
    size_t i;

    memset(out, 0, sizeof(*out));
    NX_REQUIRE_INT(nx_fdh_handle_getdump(holder, sv[0], &auth), -1);
    NX_REQUIRE_INT(nx_fdh_frame_recv(sv[1], header, sizeof(header), &rlen, fds, &nfds), 0);
    NX_CHECK_INT(rlen, 9);
    NX_CHECK_INT(header[0], 0);
    total = ((size_t)(unsigned char)header[5] << 24) |
            ((size_t)(unsigned char)header[6] << 16) |
            ((size_t)(unsigned char)header[7] << 8) | (size_t)(unsigned char)header[8];
    NX_CHECK(total <= NX_FDHOLDER_MAX);
    if (total == 0) {
        NX_CHECK_INT(nfds, 0);
        return;
    }

    for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) fds[i] = -1;
    NX_REQUIRE_INT(nx_fdh_frame_recv(sv[1], payload, sizeof(payload), &rlen, fds, &nfds), 0);
    NX_CHECK(nfds <= total);
    for (i = 0; i < nfds; i++) {
        size_t idlen;
        NX_CHECK(used + 14 <= rlen);
        idlen = (unsigned char)payload[used + 12];
        NX_CHECK(idlen > 0 && used + 14 + idlen <= rlen);
        NX_CHECK_INT(payload[used + 13 + idlen], 0);
        memcpy(out->ids[i], payload + used + 13, idlen);
        out->ids[i][idlen] = '\0';
        out->fds[i] = fds[i];
        fds[i] = -1;
        used += 14 + idlen;
    }
    out->count = nfds;
    nx_fdh_close_fds(fds, nfds);
}

static int pipe_entry(nx_fdholder *holder, const char *id, uint64_t expires_ms)
{
    int p[2];
    if (pipe(p) != 0) return -1;
    if (nx_fdh_put_entry(holder, id, p[0], expires_ms, false) != 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    return p[1];
}

static void nx_test_empty_dump(void)
{
    nx_fdholder holder;
    int sv[2];
    dump_view v;

    nx_fdholder_init(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    read_dump(&holder, sv, &v);
    NX_CHECK_INT(v.count, 0);
    close(sv[0]);
    close(sv[1]);
    nx_fdholder_close(&holder);
}

static void nx_test_consecutive_dump_is_stable(void)
{
    nx_fdholder holder;
    int sv[2];
    int w0 = -1;
    int w1 = -1;
    dump_view a;
    dump_view b;
    int fd0;
    uint64_t gen0;
    uint64_t exp0;

    nx_fdholder_init(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    w0 = pipe_entry(&holder, "one", 0);
    w1 = pipe_entry(&holder, "two", 0);
    NX_REQUIRE(w0 >= 0 && w1 >= 0);
    fd0 = holder.entries[0].fd;
    gen0 = holder.entries[0].generation;
    exp0 = holder.entries[0].expires_ms;

    read_dump(&holder, sv, &a);
    NX_CHECK_INT(a.count, 2);
    NX_CHECK((strcmp(a.ids[0], "one") == 0 && strcmp(a.ids[1], "two") == 0) ||
             (strcmp(a.ids[0], "two") == 0 && strcmp(a.ids[1], "one") == 0));
    dump_view_close(&a);

    /* A dump is read-only: the same holder yields the same snapshot and its
     * entry identity/descriptor is untouched. */
    NX_CHECK_INT(holder.entries[0].fd, fd0);
    NX_CHECK_INT(holder.entries[0].generation, gen0);
    NX_CHECK_INT(holder.entries[0].expires_ms, exp0);
    read_dump(&holder, sv, &b);
    NX_CHECK_INT(b.count, 2);
    NX_CHECK((strcmp(b.ids[0], "one") == 0 && strcmp(b.ids[1], "two") == 0) ||
             (strcmp(b.ids[0], "two") == 0 && strcmp(b.ids[1], "one") == 0));
    NX_CHECK_INT(holder.entries[0].fd, fd0);

    dump_view_close(&b);
    close(w0);
    close(w1);
    close(sv[0]);
    close(sv[1]);
    nx_fdholder_close(&holder);
}

static void nx_test_leased_entry_is_not_dumped(void)
{
    nx_fdholder holder;
    nx_fdh_auth auth = {.permissive = true};
    int sv[2];
    int lease_sv[2];
    int w = -1;
    char payload[4] = {2, 1, 'x', '\0'};
    char reply[16];
    size_t rlen = 0;
    size_t nfds = 0;
    int fds[1] = {-1};
    uint32_t token;
    char ack[4];
    dump_view v;

    nx_fdholder_init(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, lease_sv), 0);
    w = pipe_entry(&holder, "x", 0);
    NX_REQUIRE(w >= 0);
    NX_CHECK_INT(nx_fdh_handle_retrieve(&holder, lease_sv[0], payload, 4, &auth), -1);
    NX_CHECK_INT(nx_fdh_frame_recv(lease_sv[1], reply, sizeof(reply), &rlen, fds, &nfds), 0);
    NX_CHECK_INT(nfds, 1);
    token = ((uint32_t)(unsigned char)reply[1] << 24) |
            ((uint32_t)(unsigned char)reply[2] << 16) |
            ((uint32_t)(unsigned char)reply[3] << 8) |
            (uint32_t)(unsigned char)reply[4];

    read_dump(&holder, sv, &v);
    NX_CHECK_INT(v.count, 0); /* leased entries stay invisible */
    NX_CHECK(holder.entries[0].leased);
    dump_view_close(&v);

    ack[0] = (char)(token >> 24);
    ack[1] = (char)(token >> 16);
    ack[2] = (char)(token >> 8);
    ack[3] = (char)token;
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), 0);
    NX_CHECK(nx_fdh_find_entry(&holder, "x") == NULL);

    close(fds[0]);
    close(w);
    close(sv[0]);
    close(sv[1]);
    close(lease_sv[0]);
    close(lease_sv[1]);
    nx_fdholder_close(&holder);
}

static void nx_test_expired_entries_are_absent(void)
{
    nx_fdholder holder;
    int sv[2];
    int w0 = -1;
    int w1 = -1;
    dump_view v;

    nx_fdholder_init(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    w0 = pipe_entry(&holder, "live", 0);
    w1 = pipe_entry(&holder, "gone", 1); /* already due */
    NX_REQUIRE(w0 >= 0 && w1 >= 0);
    nx_fdh_expire_entries(&holder);

    read_dump(&holder, sv, &v);
    NX_CHECK_INT(v.count, 1);
    NX_CHECK(strcmp(v.ids[0], "live") == 0);
    dump_view_close(&v);

    close(w0);
    close(w1);
    close(sv[0]);
    close(sv[1]);
    nx_fdholder_close(&holder);
}


static size_t count_open_fds(void)
{
    size_t count = 0;
    int fd;
    for (fd = 0; fd < 1024; fd++) {
        if (fcntl(fd, F_GETFD) >= 0) count++;
    }
    return count;
}

/* A valid record followed by a malformed record with its own FD. The client
 * must reject the whole response and close both the stored FD and the FD that
 * arrived with the invalid record. */
static void nx_test_client_rejects_trailing_malformed_record(void)
{
    char ids[2][NX_FDHOLDER_ID_MAX];
    int fds[2] = {-1, -1};
    size_t count = 99;
    size_t before = count_open_fds();
    int sv[2];
    int p[2];
    int sendfd[1];
    char header[9] = {0};
    char payload[29] = {0};

    header[4] = 1; /* one chunk */
    header[8] = 1; /* one advertised record */

    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    NX_REQUIRE_INT(pipe(p), 0);
    NX_REQUIRE_INT(nx_fdh_frame_send(sv[1], header, sizeof(header), NULL, 0), 0);
    payload[12] = 1;
    payload[13] = 'a';
    payload[14] = '\0';
    payload[27] = 0;
    payload[28] = '\0';
    sendfd[0] = p[0];
    NX_REQUIRE_INT(nx_fdh_frame_send(sv[1], payload, sizeof(payload), sendfd, 1), 0);

    NX_CHECK_INT(nx_fdh_getdump_io(sv[0], ids, fds, 2, &count), NX_ERR_IO);
    NX_CHECK_INT(count, 0);
    NX_CHECK(fds[0] == -1 && fds[1] == -1);

    close(p[0]);
    close(p[1]);
    close(sv[0]);
    close(sv[1]);
    NX_CHECK_INT(count_open_fds(), before);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_empty_dump);
    NX_RUN(nx_test_consecutive_dump_is_stable);
    NX_RUN(nx_test_leased_entry_is_not_dumped);
    NX_RUN(nx_test_expired_entries_are_absent);
    NX_RUN(nx_test_client_rejects_trailing_malformed_record);
    NX_TEST_END();
}
