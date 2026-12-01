#define _POSIX_C_SOURCE 200809L

#include "../harness.h"
#include "fdholder-internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Consume-with-ACK: the entry is leased, not deleted, until the client
 * confirms the token. A failed/missing confirmation leaves the descriptor
 * owned by the holder; a valid ACK commits exactly once. */
static void nx_test_consume_ack_commits_on_confirmation(void)
{
    nx_fdholder holder;
    nx_fdh_auth auth;
    char payload[8];
    char reply[16];
    char ack[4];
    size_t rlen = 0;
    size_t rnfds = 0;
    int rfds[1] = {-1};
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

    payload[0] = 2;
    payload[1] = 1;
    payload[2] = 'x';
    payload[3] = '\0';
    NX_CHECK_INT(nx_fdh_handle_retrieve(&holder, sv[0], payload, 4, &auth), -1);
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], reply, sizeof(reply), &rlen, rfds, &rnfds), 0);
    NX_CHECK_INT(rlen, 5);
    NX_CHECK_INT(reply[0], 0);
    NX_CHECK_INT(rnfds, 1);
    NX_CHECK(rfds[0] >= 0);

    /* Not committed yet: the lease still owns the entry and hides it. */
    NX_CHECK(nx_fdh_find_entry(&holder, "x") != NULL);
    NX_CHECK(holder.entries[0].leased == true || holder.entries[1].leased == true);
    NX_CHECK_INT(nx_fdh_handle_retrieve(&holder, sv[0], payload, 4, &auth), EBUSY);

    ack[0] = reply[1];
    ack[1] = reply[2];
    ack[2] = reply[3];
    ack[3] = reply[4];
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), 0);
    NX_CHECK(nx_fdh_find_entry(&holder, "x") == NULL);
    NX_CHECK_INT(fcntl(entry_fd, F_GETFD), -1); /* local copy closed on commit */

    /* A replayed ACK cannot commit anything twice. */
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), ENOENT);

    close(rfds[0]);
    close(sv[0]);
    close(sv[1]);
    close(data[1]);
}

/* A lease whose client vanished expires into visibility again; it must not be
 * exported to list/getdump while leased. */
static void nx_test_consume_lease_expiry_rolls_back(void)
{
    nx_fdholder holder;
    nx_fdh_auth auth;
    char payload[4];
    char reply[16];
    size_t rlen = 0;
    size_t rnfds = 0;
    int rfds[1] = {-1};
    int sv[2];
    int data[2];
    size_t i;
    bool found = false;

    nx_fdholder_init(&holder);
    memset(&auth, 0, sizeof(auth));
    auth.permissive = true;
    NX_REQUIRE(pipe(data) == 0);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "y", data[0], 0, false), 0);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    payload[0] = 2;
    payload[1] = 1;
    payload[2] = 'y';
    payload[3] = '\0';
    NX_CHECK_INT(nx_fdh_handle_retrieve(&holder, sv[0], payload, 4, &auth), -1);
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], reply, sizeof(reply), &rlen, rfds, &rnfds), 0);
    NX_CHECK_INT(rnfds, 1);

    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        if (holder.entries[i].used && strcmp(holder.entries[i].id, "y") == 0) {
            found = true;
            holder.entries[i].lease_ms = 1; /* already expired */
        }
    }
    NX_CHECK(found);
    {
        char ack[4];

        ack[0] = reply[1];
        ack[1] = reply[2];
        ack[2] = reply[3];
        ack[3] = reply[4];
        /* A late ACK on the same connection is a rollback, not a commit. */
        NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), ENOENT);
        NX_CHECK(nx_fdh_find_entry(&holder, "y") != NULL);
    }
    nx_fdh_expire_entries(&holder);
    found = false;
    for (i = 0; i < NX_FDHOLDER_MAX; i++) {
        if (holder.entries[i].used && strcmp(holder.entries[i].id, "y") == 0) {
            found = true;
            NX_CHECK(!holder.entries[i].leased);
            NX_CHECK(fcntl(holder.entries[i].fd, F_GETFD) >= 0);
        }
    }
    NX_CHECK(found);

    close(rfds[0]);
    close(sv[0]);
    close(sv[1]);
    close(data[1]);
}


/* A slot reused after ACK/delete gets a new generation; old identities can
 * never describe the new occupant. */
static void nx_test_entry_generation_changes_on_reuse(void)
{
    nx_fdholder holder;
    int p1[2];
    int p2[2];
    uint64_t first;
    uint64_t second;

    nx_fdholder_init(&holder);
    NX_REQUIRE(pipe(p1) == 0);
    NX_REQUIRE(pipe(p2) == 0);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "g", p1[0], 0, false), 0);
    first = holder.entries[0].generation;
    NX_CHECK(first != 0);

    NX_CHECK_INT(nx_fdh_put_entry(&holder, "g", p2[0], 0, true), 0);
    second = holder.entries[0].generation;
    NX_CHECK(second != 0);
    NX_CHECK(second > first);
    NX_CHECK_INT(fcntl(p1[0], F_GETFD), -1); /* replaced fd closed */
    NX_CHECK(fcntl(p2[0], F_GETFD) >= 0);

    close(p1[1]);
    close(p2[1]);
    nx_fdholder_close(&holder); /* closes p2[0] */
}

/* Lease tokens must never wrap: a wrapped token could match an old lease.
 * Exhaustion is a hard error, not a fresh 32-bit sequence. */
static void nx_test_lease_token_exhaustion_fails_closed(void)
{
    nx_fdholder holder;
    nx_fdh_auth auth;
    char payload[4];
    int sv[2];
    int data[2];

    nx_fdholder_init(&holder);
    memset(&auth, 0, sizeof(auth));
    auth.permissive = true;
    NX_REQUIRE(pipe(data) == 0);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "x", data[0], 0, false), 0);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    holder.lease_seq = UINT32_MAX;

    payload[0] = 2;
    payload[1] = 1;
    payload[2] = 'x';
    payload[3] = '\0';
    NX_CHECK_INT(nx_fdh_handle_retrieve(&holder, sv[0], payload, 4, &auth), EOVERFLOW);
    NX_CHECK(!holder.entries[0].leased);
    NX_CHECK(fcntl(data[0], F_GETFD) >= 0);

    close(sv[0]);
    close(sv[1]);
    close(data[1]);
    nx_fdholder_close(&holder);
}

/* Drain is listener-only: stored fds survive, and the drained predicate waits
 * for unacknowledged leases instead of dropping them. */
static void nx_test_drain_waits_for_leases(void)
{
    nx_fdholder holder;
    int data[2];

    nx_fdholder_init(&holder);
    NX_REQUIRE(pipe(data) == 0);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "d", data[0], 0, false), 0);
    holder.entries[0].leased = true;
    holder.entries[0].lease_token = 9;
    holder.entries[0].lease_ms = 1; /* due */
    NX_CHECK(nx_fdh_find_entry(&holder, "d") != NULL);
    NX_CHECK(nx_fdholder_drained(&holder) == true);
    NX_CHECK(!holder.entries[0].leased);
    nx_fdholder_close(&holder);

    nx_fdholder_init(&holder);
    holder.listen_fd = 0; /* pretend still accepting */
    NX_CHECK(nx_fdholder_drained(&holder) == false);
    NX_CHECK_INT(nx_fdholder_drain(NULL), NX_ERR_INVALID_ARGUMENT);
    holder.listen_fd = -1;
    NX_CHECK(nx_fdholder_drain(&holder) == NX_OK);
    NX_CHECK(nx_fdholder_drained(&holder) == true);
    close(data[1]);
}

static void nx_test_deadline_rejects_unbounded_ttl(void)
{
    char deadline[12] = {0};
    uint64_t expires = 0;
    uint64_t sec = (uint64_t)time(NULL) + NX_FDHOLDER_TTL_MAX_MS / 1000ULL + 60ULL;
    size_t i;

    for (i = 0; i < 8; i++) {
        deadline[i] = (char)(sec >> (56 - 8 * i));
    }
    NX_CHECK_INT(nx_fdh_decode_deadline(deadline, &expires), -1);
    sec = (uint64_t)time(NULL) + 60ULL;
    for (i = 0; i < 8; i++) {
        deadline[i] = (char)(sec >> (56 - 8 * i));
    }
    NX_CHECK_INT(nx_fdh_decode_deadline(deadline, &expires), 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_consume_ack_commits_on_confirmation);
    NX_RUN(nx_test_consume_lease_expiry_rolls_back);
    NX_RUN(nx_test_entry_generation_changes_on_reuse);
    NX_RUN(nx_test_lease_token_exhaustion_fails_closed);
    NX_RUN(nx_test_drain_waits_for_leases);
    NX_RUN(nx_test_deadline_rejects_unbounded_ttl);
    NX_TEST_END();
}
