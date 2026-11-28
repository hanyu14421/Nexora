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

static bool poll_due(nx_timers *timers, nx_manager *mgr, unsigned timeout, nx_timer_event *event)
{
    return nx_timers_poll(timers, mgr, timeout, event) == NX_OK && event->due;
}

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

static long long read_stamp_value(const char *path)
{
    FILE *f = fopen(path, "r");
    long long value = -1;

    if (f == NULL) {
        return -1;
    }
    if (fscanf(f, "%lld", &value) != 1) {
        value = -1;
    }
    (void)fclose(f);
    return value;
}

/* A Persistent calendar trigger is only committed once the Manager accepts the
 * start request. A failed start must leave the on-disk cursor behind so the
 * occurrence can be recovered after a restart. */
static void nx_test_persistent_failed_start_keeps_cursor(void)
{
    char root[256];
    char state[256];
    char stamp[320];
    nx_timers timers;
    nx_timer_event event;
    nx_unit_diag diag;
    nx_error err;
    uint64_t now = 1000;

    if (!nx_tmp_make(root, sizeof(root), "timerfail") ||
        !nx_tmp_make(state, sizeof(state), "timerfailstate")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "broken", "/bin/true", "broken",
                         "[Timer]\nOnCalendar=2020-01-01 00:00:00\nPersistent=yes\n"
                         "AccuracySec=0\nUnit=broken\n"));
    (void)snprintf(stamp, sizeof(stamp), "%s/broken.stamp", state);
    NX_CHECK(nx_tmp_write(state, "broken.stamp", "1577750400\n"));
    nx_timers_init(&timers);
    if (nx_timers_load_dir(&timers, root, &diag) != NX_OK) {
        NX_CHECK(false);
        return;
    }
    nx_timers_set_state_dir(&timers, state);

    /* Rejected start: nothing is written, the occurrence stays pending. */
    err = NX_ERR_IO;
    NX_CHECK_INT(nx_timer_commit_after_start(&timers, &timers.units[0],
                                             &timers.runtimes[0], err, now, (time_t)1577750400),
                 0);
    NX_CHECK_INT(read_stamp_value(stamp), 1577750400);
    NX_CHECK(timers.runtimes[0].commit_pending);
    NX_CHECK(timers.runtimes[0].have_last_trigger);
    NX_CHECK(timers.runtimes[0].commit_retry_ms > now);
    /* The retry is throttled rather than immediate. */
    NX_CHECK_INT(nx_timers_next_delay_ms(&timers, 3600000u) >= 1000u, 1);
    (void)event;
}

/* A stamp write failure must stay visible as pending/degraded state instead of
 * being silently consumed; once the directory is writable the retry commits. */
static void nx_test_persistent_stamp_failure_recovers(void)
{
    char root[256];
    char state[256];
    char stamp[320];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "timerdegraded") ||
        !nx_tmp_make(state, sizeof(state), "timerdegradedstate")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "alive", "/bin/sleep 30", "stampless",
                         "[Timer]\nOnCalendar=2020-01-01 00:00:00\nPersistent=yes\n"
                         "AccuracySec=0\nUnit=alive\n"));
    (void)snprintf(stamp, sizeof(stamp), "%s/stampless.stamp", state);
    NX_CHECK(nx_tmp_write(state, "stampless.stamp", "1577750400\n"));
    nx_manager_init(&mgr);
    nx_timers_init(&timers);
    if (nx_manager_load_dir(&mgr, root, &diag) != NX_OK ||
        nx_timers_load_dir(&timers, root, &diag) != NX_OK) {
        NX_CHECK(false);
        return;
    }
    nx_timers_set_state_dir(&timers, state);
    if (nx_timers_start(&timers, &mgr) != NX_OK) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK_INT(chmod(state, 0500), 0);
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_INT(event.error, NX_OK);
    NX_CHECK(timers.runtimes[0].commit_pending);
    NX_CHECK(timers.runtimes[0].persistence_degraded);
    NX_CHECK_INT(read_stamp_value(stamp), 1577750400);
    NX_CHECK_INT(chmod(state, 0700), 0);
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 1200, &event), NX_OK);
    NX_CHECK(!timers.runtimes[0].commit_pending);
    NX_CHECK(!timers.runtimes[0].persistence_degraded);
    NX_CHECK(read_stamp_value(stamp) > 1577750400);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_persistent_failed_start_keeps_cursor);
    NX_RUN(nx_test_persistent_stamp_failure_recovers);
    NX_TEST_END();
}
