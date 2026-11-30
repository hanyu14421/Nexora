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
    if (nx_timers_load_dir(timers, root, &diag) != NX_OK) {
        return false;
    }
    return nx_timers_start(timers, mgr) == NX_OK;
}

static bool poll_due(nx_timers *timers, nx_manager *mgr, unsigned timeout, nx_timer_event *event)
{
    return nx_timers_poll(timers, mgr, timeout, event) == NX_OK && event->due;
}

static void nx_test_on_active(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    if (!nx_tmp_make(root, sizeof(root), "timeractive")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 1", "sleeper",
                         "[Timer]\nOnActiveSec=50ms\nAccuracySec=0\nUnit=sleeper\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_STR(event.service, "sleeper");
    NX_CHECK_INT(event.error, NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "sleeper", NX_SERVICE_RUNNING, 1000), NX_OK);
    /* The Timer occurrence is associated with a real Manager request token;
     * a successful job result is observable through the ledger. */
    NX_CHECK(timers.runtimes[0].producer_registered);
    NX_CHECK(timers.runtimes[0].occurrence_token_valid);
    NX_CHECK(timers.runtimes[0].accepted_high_water > 0);
    {
        nx_start_request_status status = NX_START_REQUEST_UNKNOWN;
        nx_error task_result = NX_ERR_INTERNAL;
        NX_CHECK_INT(nx_manager_start_request_query(&mgr, &timers.runtimes[0].occurrence_token,
                                                   &status, &task_result), NX_OK);
        NX_CHECK_INT(status, NX_START_REQUEST_SUCCEEDED);
        NX_CHECK_INT(task_result, NX_OK);
    }
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_startup_and_boot(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;

    if (!nx_tmp_make(root, sizeof(root), "timerstartup")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 1", "startup",
                         "[Timer]\nOnStartupSec=20ms\nOnBootSec=0\nAccuracySec=0\nUnit=sleeper\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_STR(event.service, "sleeper");
    NX_CHECK_INT(event.error, NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "sleeper", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_unit_active_repeat(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    unsigned fires = 0;
    int i;

    if (!nx_tmp_make(root, sizeof(root), "timeractiveunit")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 1", "sleeper",
                         "[Timer]\nOnActiveSec=20ms\nOnUnitActiveSec=60ms\n"
                         "AccuracySec=0\nUnit=sleeper\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    for (i = 0; i < 4; i++) {
        if (poll_due(&timers, &mgr, 1000, &event)) {
            fires++;
            NX_CHECK_INT(event.error, NX_OK);
        }
    }
    NX_CHECK_INT(fires, 2);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "sleeper", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_unit_inactive_restart(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    unsigned fires = 0;

    if (!nx_tmp_make(root, sizeof(root), "timerinactive")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "short", "/bin/sleep 0.15", "short",
                         "[Timer]\nOnUnitInactiveSec=40ms\n"
                         "AccuracySec=0\nUnit=short\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_INT(event.error, NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "short", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "short", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    fires++;
    NX_CHECK_INT(event.error, NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "short", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK_INT(fires, 1);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_persistent_missed_calendar(void)
{
    char root[256];
    char state[256];
    char stamp[320];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    FILE *f;
    time_t after;

    if (!nx_tmp_make(root, sizeof(root), "timerpersist")) {
        NX_CHECK(false);
        return;
    }
    if (!nx_tmp_make(state, sizeof(state), "timerstate")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "once", "/bin/true", "missed",
                         "[Timer]\nOnCalendar=2020-01-01 00:00:00\nPersistent=yes\n"
                         "AccuracySec=0\nUnit=once\n"));
    (void)snprintf(stamp, sizeof(stamp), "%s/missed.stamp", state);
    f = fopen(stamp, "w");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        NX_CHECK(fprintf(f, "1577750400\n") == 11); /* 2019-12-31 */
        NX_CHECK(fclose(f) == 0);
    }
    {
        nx_unit_diag diag;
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
    }
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_STR(event.service, "once");
    NX_CHECK_INT(event.error, NX_OK);
    after = time(NULL);
    f = fopen(stamp, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        long long value = 0;
        NX_CHECK(fscanf(f, "%lld", &value) == 1);
        NX_CHECK((time_t)value >= after - 1);
        NX_CHECK(fclose(f) == 0);
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_persistent_no_repeat(void)
{
    char root[256];
    char state[256];
    char stamp[320];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_unit_diag diag;
    FILE *f;

    if (!nx_tmp_make(root, sizeof(root), "timerrepeat")) {
        NX_CHECK(false);
        return;
    }
    if (!nx_tmp_make(state, sizeof(state), "timerrepeatstate")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "daily", "/bin/true", "repeat",
                         "[Timer]\nOnCalendar=daily\nOnCalendar=*-*-* 12:00:00\n"
                         "Persistent=yes\nAccuracySec=0\nUnit=daily\n"));
    (void)snprintf(stamp, sizeof(stamp), "%s/repeat.stamp", state);
    f = fopen(stamp, "w");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        NX_CHECK(fprintf(f, "1577750400\n") == 11);
        NX_CHECK(fclose(f) == 0);
    }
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
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_INT(event.error, NX_OK);
    /* A single catch-up window consumes the missed occurrence; the very next
     * poll must not replay it or the other stale trigger. */
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 50, &event), NX_OK);
       NX_CHECK(!event.due);
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 50, &event), NX_OK);
    NX_CHECK(!event.due);
    NX_CHECK(nx_timers_next_delay_ms(&timers, 3600000u) > 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_unknown_service_rejected(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "timerghost")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    NX_CHECK(nx_tmp_write(root, "ghost.timer",
                          "[Timer]\nOnActiveSec=10ms\nUnit=missing\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_ERR_NOT_FOUND);
    NX_CHECK(strstr(nx_timers_error(&timers), "unknown service") != NULL);
}

static void nx_test_persistent_requires_state_dir(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "timerpersist2")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    NX_CHECK(nx_tmp_write(root, "p.service", "[Service]\nExecStart=/bin/true\n"));
    NX_CHECK(nx_tmp_write(root, "p.timer",
                          "[Timer]\nOnCalendar=daily\nPersistent=yes\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(strstr(nx_timers_error(&timers), "state directory") != NULL);
}

static void nx_test_persistent_stamp_malformed(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;
    const char *bad[] = {"", "123garbage\n", "-5\n", "999999999999999999999999\n"};
    size_t i;

    nx_manager_init(&mgr);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        if (!nx_tmp_make(root, sizeof(root), "timerstamp")) {
            NX_CHECK(false);
            return;
        }
        NX_CHECK(nx_tmp_write(root, "p.service", "[Service]\nExecStart=/bin/true\n"));
        NX_CHECK(nx_tmp_write(root, "p.timer",
                              "[Timer]\nOnCalendar=daily\nPersistent=yes\n"));
        NX_CHECK(nx_tmp_write(root, "p.stamp", bad[i]));
        NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
        NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
        nx_timers_set_state_dir(&timers, root);
        NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_ERR_IO);
        NX_CHECK(strstr(nx_timers_error(&timers), "unreadable or malformed") != NULL);
        nx_manager_init(&mgr);
    }
}

static void nx_test_persistent_stamp_valid(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "timerstampok")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    NX_CHECK(nx_tmp_write(root, "p.service", "[Service]\nExecStart=/bin/true\n"));
    NX_CHECK(nx_tmp_write(root, "p.timer",
                          "[Timer]\nOnCalendar=daily\nPersistent=yes\n"));
    NX_CHECK(nx_tmp_write(root, "p.stamp", "1700000000\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    nx_timers_set_state_dir(&timers, root);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_randomized_fixed_delay(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;

    if (!nx_tmp_make(root, sizeof(root), "timerrandom")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 1", "sleeper",
                         "[Timer]\nOnActiveSec=10ms\nAccuracySec=0\n"
                         "RandomizedDelaySec=500ms\nFixedRandomDelay=yes\nUnit=sleeper\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK_INT(timers.runtimes[0].random_offset_us <= 500000, 1);
    NX_CHECK(timers.runtimes[0].triggers[0].scheduled);
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_STR(event.service, "sleeper");
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_timezone_change(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    const char *old_tz = getenv("TZ");

    if (!nx_tmp_make(root, sizeof(root), "timertz")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setenv("TZ", "UTC0", 1) == 0);
    tzset();
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 1", "sleeper",
                         "[Timer]\nOnTimezoneChange=yes\nUnit=sleeper\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setenv("TZ", "UTC-8", 1) == 0);
    tzset();
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_STR(event.service, "sleeper");
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    if (old_tz != NULL) {
        (void)setenv("TZ", old_tz, 1);
    } else {
        (void)unsetenv("TZ");
    }
    tzset();
}

static void nx_test_remain_after_elapse(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;

    if (!nx_tmp_make(root, sizeof(root), "timerremain")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 1", "sleeper",
                         "[Timer]\nOnCalendar=2020-01-01 00:00:00\n"
                         "RemainAfterElapse=yes\nUnit=sleeper\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(timers.runtimes[0].elapsed);
    NX_CHECK(!poll_due(&timers, &mgr, 10, &event));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_accuracy_rounds(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;

    if (!nx_tmp_make(root, sizeof(root), "timeracc")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "once", "/bin/true", "acc",
                         "[Timer]\nOnActiveSec=1ms\nAccuracySec=100ms\nUnit=once\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_timers_next_delay_ms(&timers, 1000) <= 100);
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_INT(event.error, NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static long fake_dst_offset(time_t now)
{
    (void)now;
    return -4 * 3600;
}

static void nx_test_dst_change_triggers_activation(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    const char *old_tz = getenv("TZ");

    if (!nx_tmp_make(root, sizeof(root), "timerdstpoll")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setenv("TZ", "UTC0", 1) == 0);
    tzset();
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 1", "sleeper",
                         "[Timer]\nOnTimezoneChange=yes\nUnit=sleeper\n"));
    nx_timer_set_tz_offset_hook(NULL);
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        nx_timer_set_tz_offset_hook(NULL);
        return;
    }
    nx_timer_set_tz_offset_hook(fake_dst_offset);
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_STR(event.service, "sleeper");
    nx_timer_set_tz_offset_hook(NULL);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    if (old_tz != NULL) {
        (void)setenv("TZ", old_tz, 1);
    } else {
        (void)unsetenv("TZ");
    }
    tzset();
}

static int tz_identity_phase;

static bool scripted_tz_identity(uint64_t *out)
{
    if (tz_identity_phase == 0) {
        *out = 0x1111u;
        return true;
    }
    if (tz_identity_phase == 1) {
        return false;
    }
    *out = 0x2222u;
    return true;
}

static void nx_test_timezone_identity_failure_recovers(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;

    if (!nx_tmp_make(root, sizeof(root), "timertzfail")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 1", "sleeper",
                         "[Timer]\nOnTimezoneChange=yes\nUnit=sleeper\n"));
    tz_identity_phase = 0;
    nx_timer_set_identity_hook(scripted_tz_identity);
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        nx_timer_set_identity_hook(NULL);
        return;
    }
    tz_identity_phase = 1;
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 50, &event), NX_OK);
    NX_CHECK(!event.due);
    tz_identity_phase = 2;
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_STR(event.service, "sleeper");
    nx_timer_set_identity_hook(NULL);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_unit_active_uses_activation_time(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_unit_diag diag;
    struct timespec ts = {0, 200 * 1000 * 1000};

    if (!nx_tmp_make(root, sizeof(root), "timeractivebase")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 5", "sleeper",
                         "[Timer]\nOnUnitActiveSec=50ms\nAccuracySec=0\nUnit=sleeper\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "sleeper"), NX_OK);
    (void)nanosleep(&ts, NULL);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    NX_CHECK(poll_due(&timers, &mgr, 0, &event));
    NX_CHECK_STR(event.service, "sleeper");
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_stop_restart_uses_new_generation(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_timer_producer_ref old_producer;

    if (!nx_tmp_make(root, sizeof(root), "timerrestartgen")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "sleeper", "/bin/sleep 5", "sleeper",
                         "[Timer]\nOnActiveSec=10ms\nAccuracySec=0\nUnit=sleeper\n"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_INT(event.error, NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "sleeper", NX_SERVICE_RUNNING, 1000), NX_OK);
    old_producer = timers.runtimes[0].producer;
    NX_CHECK(timers.runtimes[0].producer_registered);

    /* Stopping the Timer while the old service is still running must close
     * only its producer generation, not the Manager or the service. */
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "sleeper"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    NX_CHECK(timers.runtimes[0].producer_registered);
    NX_CHECK(timers.runtimes[0].producer.producer_incarnation !=
             old_producer.producer_incarnation);

    /* A new occurrence in the new generation sees the old run and is not
     * accepted; it must not reuse the old generation's watermark. */
    NX_CHECK(poll_due(&timers, &mgr, 1000, &event));
    NX_CHECK_INT(timers.runtimes[0].accepted_high_water, 0);
    /* ALREADY_RUNNING_OTHER is not accepted and does not consume a formal
     * request sequence, so a later retry cannot leave a permanent gap. */
    NX_CHECK_INT(timers.runtimes[0].pending_high_water, 0);
    NX_CHECK_INT(timers.runtimes[0].occurrence_token.request_seq, 0);
    NX_CHECK_INT(nx_manager_stop(&mgr, "sleeper"), NX_OK);
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_on_active);
    NX_RUN(nx_test_stop_restart_uses_new_generation);
    NX_RUN(nx_test_startup_and_boot);
    NX_RUN(nx_test_unit_active_repeat);
    NX_RUN(nx_test_unit_inactive_restart);
    NX_RUN(nx_test_persistent_missed_calendar);
    NX_RUN(nx_test_persistent_no_repeat);
    NX_RUN(nx_test_unknown_service_rejected);
    NX_RUN(nx_test_persistent_requires_state_dir);
    NX_RUN(nx_test_persistent_stamp_malformed);
    NX_RUN(nx_test_persistent_stamp_valid);
    NX_RUN(nx_test_randomized_fixed_delay);
    NX_RUN(nx_test_timezone_change);
    NX_RUN(nx_test_dst_change_triggers_activation);
    NX_RUN(nx_test_timezone_identity_failure_recovers);
    NX_RUN(nx_test_remain_after_elapse);
    NX_RUN(nx_test_accuracy_rounds);
    NX_RUN(nx_test_unit_active_uses_activation_time);
    NX_TEST_END();
}
