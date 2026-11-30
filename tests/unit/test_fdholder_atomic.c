#define _POSIX_C_SOURCE 200809L

#include "../harness.h"
#include "fdholder-internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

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

/* SETDUMP must reject a frame targeting a leased entry before replacing any
 * earlier entry. A half-applied dump is not an acceptable failure mode. */
static void nx_test_setdump_leased_target_is_atomic(void)
{
    nx_fdholder holder;
    char payload[64];
    int fds[2];
    int p1[2];
    int p2[2];
    int n1[2];
    int n2[2];
    unsigned remaining = 2;
    nx_fdholder_entry *keep;
    size_t base;
    size_t used = 0;

    nx_fdholder_init(&holder);
    NX_REQUIRE(pipe(p1) == 0);
    NX_REQUIRE(pipe(p2) == 0);
    NX_REQUIRE(pipe(n1) == 0);
    NX_REQUIRE(pipe(n2) == 0);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "keep", p1[0], 0, false), 0);
    NX_CHECK_INT(nx_fdh_put_entry(&holder, "busy", p2[0], 0, false), 0);
    keep = nx_fdh_find_entry(&holder, "keep");
    NX_REQUIRE(keep != NULL);
    {
        nx_fdholder_entry *busy = nx_fdh_find_entry(&holder, "busy");
        NX_REQUIRE(busy != NULL);
        busy->leased = true;
        busy->lease_token = 7;
        busy->lease_ms = 1; /* irrelevant: the precheck only looks at leased */
    }
    fds[0] = n1[0];
    fds[1] = n2[0];

    base = used;
    pack_deadline(payload + used, UINT64_MAX, 0);
    payload[used + 12] = 4;
    memcpy(payload + used + 13, "keep", 4);
    payload[used + 17] = '\0';
    used += 18;
    pack_deadline(payload + used, UINT64_MAX, 0);
    payload[used + 12] = 4;
    memcpy(payload + used + 13, "busy", 4);
    payload[used + 17] = '\0';
    used += 18;

    NX_CHECK_INT(nx_fdh_handle_setdump_data(&holder, -1, payload + base, used - base, fds, 2,
                                            &remaining),
                 EBUSY);
    NX_CHECK(nx_fdh_find_entry(&holder, "keep") == keep);
    NX_CHECK(fcntl(p1[0], F_GETFD) >= 0); /* original keep fd untouched */
    NX_CHECK(fcntl(p2[0], F_GETFD) >= 0); /* leased busy fd untouched */
    NX_CHECK_INT(fcntl(n1[0], F_GETFD), -1);    /* rejected input closed */
    NX_CHECK_INT(fcntl(n2[0], F_GETFD), -1);

    close(p1[1]);
    close(p2[1]);
    close(n1[1]);
    close(n2[1]);
    nx_fdholder_close(&holder);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_setdump_leased_target_is_atomic);
    NX_TEST_END();
}
