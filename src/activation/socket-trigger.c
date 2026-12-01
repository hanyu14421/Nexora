#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <stdint.h>

#include <stdio.h>
#include <time.h>

static unsigned now_ms(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

bool nx_socket_trigger_limit_hit(nx_socket_runtime *rt)
{
    unsigned now;
    unsigned interval_ms;

    if (rt == NULL || rt->trigger_limit_burst == 0) {
        return false;
    }
    now = now_ms();
    interval_ms = rt->trigger_limit_interval_sec * 1000u;
    if (rt->trigger_window_start_ms == 0 || now - rt->trigger_window_start_ms >= interval_ms) {
        rt->trigger_window_start_ms = now;
        rt->trigger_count = 0;
    }
    if (rt->trigger_count >= rt->trigger_limit_burst) {
        return true;
    }
    rt->trigger_count++;
    return false;
}
