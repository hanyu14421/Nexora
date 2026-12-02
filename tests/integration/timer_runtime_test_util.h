#ifndef NEXORA_TEST_TIMER_RUNTIME_UTIL_H
#define NEXORA_TEST_TIMER_RUNTIME_UTIL_H

#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"
#include "../../src/timer/timer-internal.h"

static bool setup_units(const char *root, const char *service_name, const char *exec_start,
                        const char *timer_name, const char *timer_text)
{
    char service[512];
    char file[96];
    (void)snprintf(service, sizeof(service),
                   "[Service]\nType=simple\nExecStart=%s\nTimeoutStopSec=2\nRestart=no\n",
                   exec_start);
    (void)snprintf(file, sizeof(file), "%s.service", service_name);
    if (!nx_tmp_write(root, file, service)) {
        return false;
    }
    (void)snprintf(file, sizeof(file), "%s.timer", timer_name);
    return nx_tmp_write(root, file, timer_text);
}

static bool prepare(nx_manager *mgr, nx_timers *timers, const char *root)
{
    nx_unit_diag diag;
    nx_manager_init(mgr);
    if (nx_manager_load_dir(mgr, root, &diag) != NX_OK) {
        return false;
    }
    nx_timers_init(timers);
    if (nx_timers_load_dir(timers, root, &diag) != NX_OK) {
        return false;
    }
    return nx_timers_start(timers, mgr) == NX_OK;
}

static bool poll_due(nx_timers *timers, nx_manager *mgr, unsigned timeout, nx_timer_event *event)
{
    return nx_timers_poll(timers, mgr, timeout, event) == NX_OK && event->due;
}

#endif
