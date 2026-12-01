#define _POSIX_C_SOURCE 200809L

#include "../harness.h"
#include "fdholder-internal.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void pack_deadline(char out[12], uint64_t sec, uint32_t nano)
{
    int i;

    for (i = 0; i < 8; i++) out[i] = (char)(sec >> (56 - 8 * i));
    for (i = 0; i < 4; i++) out[8 + i] = (char)(nano >> (24 - 8 * i));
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


int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_setdump_multi_frame_is_atomic);
    NX_TEST_END();
}
