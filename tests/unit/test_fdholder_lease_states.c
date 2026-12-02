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

/* Deterministic TTL scenarios for the consume-with-ACK lease. Every state
 * change goes through the production retrieve/ACK/expire handlers; only the
 * monotonic clock is injected so the 60s lease does not need a real sleep. */

static uint64_t fake_now;

static uint64_t fake_clock(void)
{
    return fake_now;
}

static void holder_for_test(nx_fdholder *holder)
{
    nx_fdholder_init(holder);
    fake_now = 1000;
    nx_fdh_set_clock(holder, fake_clock);
}

static int store_fd(nx_fdholder *holder, const char *id, uint64_t expires_ms, int *out_fd)
{
    int p[2];

    if (pipe(p) != 0) {
        return -1;
    }
    if (nx_fdh_put_entry(holder, id, p[0], expires_ms, false) != 0) {
        close(p[0]);
        close(p[1]);
        return -1;
    }
    *out_fd = p[0];
    return p[1]; /* write end keeps the descriptor visibly open */
}

/* Returns -1 on a production failure, 0 on success. Token is filled from the
 * retrieve reply; the received descriptor is the caller's. */
static int lease_entry(nx_fdholder *holder, int sv[2], const char *id, uint32_t *token,
                       int *client_fd)
{
    char payload[NX_FDHOLDER_ID_MAX + 3];
    char reply[16];
    size_t rlen = 0;
    size_t rnfds = 0;
    int rfds[1] = {-1};
    nx_fdh_auth auth;

    memset(&auth, 0, sizeof(auth));
    auth.permissive = true;
    payload[0] = 2;
    payload[1] = (char)strlen(id);
    memcpy(payload + 2, id, strlen(id));
    payload[2 + strlen(id)] = '\0';
    if (nx_fdh_handle_retrieve(holder, sv[0], payload, 3 + strlen(id), &auth) != -1) {
        return -1;
    }
    if (nx_fdh_frame_recv(sv[1], reply, sizeof(reply), &rlen, rfds, &rnfds) != 0 ||
        rlen != 5 || reply[0] != 0 || rnfds != 1 || rfds[0] < 0) {
        nx_fdh_close_fds(rfds, rnfds);
        return -1;
    }
    *token = ((uint32_t)(unsigned char)reply[1] << 24) |
             ((uint32_t)(unsigned char)reply[2] << 16) |
             ((uint32_t)(unsigned char)reply[3] << 8) |
             (uint32_t)(unsigned char)reply[4];
    *client_fd = rfds[0];
    return 0;
}

static void ack_bytes(uint32_t token, char out[4])
{
    out[0] = (char)(token >> 24);
    out[1] = (char)(token >> 16);
    out[2] = (char)(token >> 8);
    out[3] = (char)token;
}

static void close_pair(int sv[2])
{
    close(sv[0]);
    close(sv[1]);
}

/* ACK is identity-bound: another lease's token, a zero token and a replayed
 * token must all leave the live lease untouched. */
static void nx_test_ack_identity_and_replay(void)
{
    nx_fdholder holder;
    int sv[2];
    int data_w = -1;
    int client = -1;
    uint32_t token = 0;
    uint32_t other_token = 0;
    char ack[4];

    holder_for_test(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    data_w = store_fd(&holder, "x", 0, &client);
    NX_REQUIRE(data_w >= 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv, "x", &token, &client), 0);
    NX_CHECK(token != 0);

    other_token = token == UINT32_MAX ? token - 1 : token + 1;
    ack_bytes(other_token, ack);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), ENOENT);
    NX_CHECK(nx_fdh_find_entry(&holder, "x") != NULL);
    NX_CHECK(holder.entries[0].leased);

    ack_bytes(0, ack);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), EPROTO);
    NX_CHECK(holder.entries[0].leased);

    ack_bytes(token, ack);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), 0);
    NX_CHECK(nx_fdh_find_entry(&holder, "x") == NULL);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), ENOENT);

    close(client);
    close(data_w);
    close_pair(sv);
    nx_fdholder_close(&holder);
}

/* Lease rollback must restore visibility without deleting the descriptor. */
static void nx_test_ttl_rollback_restores_visibility(void)
{
    nx_fdholder holder;
    nx_fdh_auth auth;
    int sv[2];
    int data_w = -1;
    int holder_fd = -1;
    int client = -1;
    int second = -1;
    uint32_t token = 0;
    char payload[4] = {0, 1, 'x', '\0'};
    char reply[16];
    size_t rlen = 0;
    size_t rnfds = 0;
    int rfds[1] = {-1};

    holder_for_test(&holder);
    memset(&auth, 0, sizeof(auth));
    auth.permissive = true;
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    data_w = store_fd(&holder, "x", 0, &holder_fd);
    NX_REQUIRE(data_w >= 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv, "x", &token, &client), 0);
    NX_CHECK(nx_fdh_find_entry(&holder, "x") != NULL);
    NX_CHECK(holder.entries[0].leased);

    fake_now += NX_FDHOLDER_LEASE_MS; /* exactly at the deadline */
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, (char[4]){0, 0, 0, 0}, 4), EPROTO);
    nx_fdh_expire_entries(&holder);
    NX_CHECK(nx_fdh_find_entry(&holder, "x") != NULL);
    NX_CHECK(!holder.entries[0].leased);
    NX_CHECK_INT(fcntl(holder.entries[0].fd, F_GETFD), 0);

    /* A peek retrieve now sees the same entry and its descriptor. */
    NX_CHECK_INT(nx_fdh_handle_retrieve(&holder, sv[0], payload, 4, &auth), -1);
    NX_CHECK_INT(nx_fdh_frame_recv(sv[1], reply, sizeof(reply), &rlen, rfds, &rnfds), 0);
    NX_CHECK_INT(reply[0], 0);
    NX_CHECK_INT(rnfds, 1);
    second = rfds[0];
    NX_CHECK(second >= 0);
    NX_CHECK(nx_fdh_find_entry(&holder, "x") != NULL);

    close(second);
    close(client);
    close(data_w);
    close_pair(sv);
    nx_fdholder_close(&holder);
}

/* An ACK that arrives at or after the deadline rolls back and is rejected. */
static void nx_test_delayed_ack_is_rejected(void)
{
    nx_fdholder holder;
    int sv[2];
    int data_w = -1;
    int client = -1;
    uint32_t token = 0;
    char ack[4];

    holder_for_test(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    data_w = store_fd(&holder, "late", 0, &client);
    NX_REQUIRE(data_w >= 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv, "late", &token, &client), 0);
    NX_CHECK(holder.entries[0].leased);
    NX_CHECK_INT(holder.entries[0].lease_ms, 1000 + NX_FDHOLDER_LEASE_MS);

    fake_now = holder.entries[0].lease_ms;
    ack_bytes(token, ack);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), ENOENT);
    NX_CHECK(nx_fdh_find_entry(&holder, "late") != NULL);
    NX_CHECK(!holder.entries[0].leased);
    NX_CHECK_INT(fcntl(holder.entries[0].fd, F_GETFD), 0);

    close(client);
    close(data_w);
    close_pair(sv);
    nx_fdholder_close(&holder);
}

/* Entry TTL wins over a live lease: the slot is freed and the ACK is stale. */
static void nx_test_entry_ttl_wins_over_lease(void)
{
    nx_fdholder holder;
    int sv[2];
    int data_w = -1;
    int holder_fd = -1;
    int client = -1;
    uint32_t token = 0;
    char ack[4];

    holder_for_test(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    data_w = store_fd(&holder, "short", fake_now + 1000, &holder_fd);
    NX_REQUIRE(data_w >= 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv, "short", &token, &client), 0);
    NX_CHECK(holder.entries[0].leased);

    fake_now += 1000;
    nx_fdh_expire_entries(&holder);
    NX_CHECK(nx_fdh_find_entry(&holder, "short") == NULL);
    NX_CHECK_INT(fcntl(holder_fd, F_GETFD), -1);
    ack_bytes(token, ack);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), ENOENT);
    NX_CHECK_INT(nx_fdh_handle_retrieve(&holder, sv[0], (char[4]){0, 1, 's', '\0'}, 4,
                                         &(nx_fdh_auth){.permissive = true}),
                 ENOENT);

    close(client);
    close(data_w);
    close_pair(sv);
    nx_fdholder_close(&holder);
}

/* Drain stops accepting but waits for the outstanding lease; expiry releases
 * the predicate without deleting the entry. */
static void nx_test_drain_waits_for_lease_then_expires(void)
{
    nx_fdholder holder;
    int sv[2];
    int data_w = -1;
    int client = -1;
    uint32_t token = 0;

    holder_for_test(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    data_w = store_fd(&holder, "d", 0, &client);
    NX_REQUIRE(data_w >= 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv, "d", &token, &client), 0);
    holder.listen_fd = -1; /* pretend the listener was already drained */

    NX_CHECK(nx_fdholder_drained(&holder) == false);
    fake_now += NX_FDHOLDER_LEASE_MS;
    NX_CHECK(nx_fdholder_drained(&holder) == true);
    NX_CHECK(nx_fdh_find_entry(&holder, "d") != NULL);

    close(client);
    close(data_w);
    close_pair(sv);
    nx_fdholder_close(&holder);
}

/* Close is shutdown, not rollback: the holder closes its copy while the
 * already-received client descriptor remains valid. */
static void nx_test_close_while_leased(void)
{
    nx_fdholder holder;
    int sv[2];
    int data_w = -1;
    int holder_fd = -1;
    int client = -1;
    uint32_t token = 0;

    holder_for_test(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    data_w = store_fd(&holder, "c", 0, &holder_fd);
    NX_REQUIRE(data_w >= 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv, "c", &token, &client), 0);
    NX_CHECK(holder.entries[0].leased);

    nx_fdholder_close(&holder);
    NX_CHECK_INT(fcntl(holder_fd, F_GETFD), -1);
    NX_CHECK(fcntl(client, F_GETFD) >= 0);

    close(client);
    close(data_w);
    close_pair(sv);
}

/* Leases are per-entry: committing one must not commit or expose another. */
static void nx_test_multiple_leases_are_independent(void)
{
    nx_fdholder holder;
    int sv_a[2];
    int sv_b[2];
    int a_w = -1;
    int b_w = -1;
    int a_client = -1;
    int b_client = -1;
    uint32_t a_token = 0;
    uint32_t b_token = 0;
    char ack[4];

    holder_for_test(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv_a), 0);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv_b), 0);
    a_w = store_fd(&holder, "a", 0, &a_client);
    b_w = store_fd(&holder, "b", 0, &b_client);
    NX_REQUIRE(a_w >= 0 && b_w >= 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv_a, "a", &a_token, &a_client), 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv_b, "b", &b_token, &b_client), 0);
    NX_CHECK(a_token != b_token);

    ack_bytes(a_token, ack);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), 0);
    NX_CHECK(nx_fdh_find_entry(&holder, "a") == NULL);
    NX_CHECK(nx_fdh_find_entry(&holder, "b") != NULL);
    NX_CHECK(holder.entries[1].leased);

    ack_bytes(b_token, ack);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), 0);
    NX_CHECK(nx_fdh_find_entry(&holder, "b") == NULL);

    close(a_client);
    close(b_client);
    close(a_w);
    close(b_w);
    close_pair(sv_a);
    close_pair(sv_b);
    nx_fdholder_close(&holder);
}


/* Current wire contract has no connection identity in the ACK handler: a
 * token is a holder-global bearer value. A second connection holding the same
 * token can commit the lease. This test pins the observable behavior so a
 * future connection-binding change must be a deliberate contract change. */
static void nx_test_ack_token_is_bearer(void)
{
    nx_fdholder holder;
    int sv_a[2];
    int sv_b[2];
    int data_w = -1;
    int holder_fd = -1;
    int client = -1;
    uint32_t token = 0;
    char ack[4];

    holder_for_test(&holder);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv_a), 0);
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv_b), 0);
    data_w = store_fd(&holder, "bearer", 0, &holder_fd);
    NX_REQUIRE(data_w >= 0);
    NX_REQUIRE_INT(lease_entry(&holder, sv_a, "bearer", &token, &client), 0);

    /* sv_b represents a different client connection; the handler has no
     * connection argument, so possession of the token is sufficient. */
    ack_bytes(token, ack);
    NX_CHECK_INT(nx_fdh_handle_ack(&holder, ack, sizeof(ack)), 0);
    NX_CHECK(nx_fdh_find_entry(&holder, "bearer") == NULL);

    close(client);
    close(data_w);
    close_pair(sv_a);
    close_pair(sv_b);
    nx_fdholder_close(&holder);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_ack_identity_and_replay);
    NX_RUN(nx_test_ttl_rollback_restores_visibility);
    NX_RUN(nx_test_delayed_ack_is_rejected);
    NX_RUN(nx_test_entry_ttl_wins_over_lease);
    NX_RUN(nx_test_drain_waits_for_lease_then_expires);
    NX_RUN(nx_test_close_while_leased);
    NX_RUN(nx_test_multiple_leases_are_independent);
    NX_RUN(nx_test_ack_token_is_bearer);
    NX_TEST_END();
}
