#define _POSIX_C_SOURCE 200809L

#include "fdholder-internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static uint64_t fuzz_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    int pair[2] = {-1, -1};
    int fds[NX_FDHOLDER_WIRE_FDS_MAX];
    char payload[NX_FDHOLDER_WIRE_PAYLOAD_MAX];
    size_t received = 0;
    size_t nfds = 0;
    size_t sent = 0;
    size_t i;
    uint64_t expires = 0;

    if (size > NX_FDHOLDER_WIRE_PAYLOAD_MAX + NX_FDHOLDER_WIRE_HEADER) return 0;
    for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) fds[i] = -1;
    if (size >= 12u) (void)nx_fdh_decode_deadline((const char *)data, &expires);

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return 0;
    while (sent < size) {
        ssize_t n = write(pair[0], data + sent, size - sent);
        if (n <= 0) break;
        sent += (size_t)n;
    }
    (void)shutdown(pair[0], SHUT_WR);
    nx_fdh_wire_set_deadline(fuzz_now_ms() + 1000u);
    (void)nx_fdh_frame_recv(pair[1], payload, sizeof(payload), &received, fds, &nfds);
    nx_fdh_wire_set_deadline(0);
    nx_fdh_close_fds(fds, nfds);
    (void)close(pair[0]);
    (void)close(pair[1]);
    return 0;
}
