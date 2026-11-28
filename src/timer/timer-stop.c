#define _POSIX_C_SOURCE 200809L

#include "nexora/timer/timer.h"

#include <string.h>

nx_error nx_timers_stop(nx_timers *timers)
{
    if (timers == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(timers->runtimes, 0, sizeof(timers->runtimes));
    timers->started = false;
    return NX_OK;
}
