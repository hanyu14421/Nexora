#define _POSIX_C_SOURCE 200809L

#include "timer_runtime_test_util.h"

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

static void nx_test_calendar_rebase_on_wall_jump(void)
{
    nx_timer_unit unit;
    nx_timer_runtime rt;
    const uint64_t mono_base = 1000000ULL;
    const time_t wall_base = (time_t)1700000000;

    memset(&unit, 0, sizeof(unit));
    memset(&rt, 0, sizeof(rt));
    unit.trigger_count = 1;
    unit.triggers[0].kind = NX_TIMER_TRIGGER_CALENDAR;
    unit.accuracy_us = 1;
    rt.triggers[0].scheduled = true;
    rt.triggers[0].calendar = true;
    rt.triggers[0].calendar_wall = wall_base + 10;
    rt.triggers[0].due = mono_base + 10000000ULL;
    rt.have_clock_baseline = true;
    rt.last_wall = wall_base;
    rt.last_mono = mono_base;
    rt.last_tz_identity_valid = false;

    /* Forward +5s wall jump after +1s monotonic: the remaining deadline
     * drops from 10s to 5s, landing at mono_base + 6s. */
    nx_timer_detect_clock_changes(&unit, &rt, mono_base + 1000000ULL,
                                  wall_base + 5);
    NX_CHECK_INT(rt.triggers[0].due, mono_base + 6000000ULL);
    NX_CHECK(rt.triggers[0].scheduled);

    /* Backward 10s wall jump after another +1s monotonic: the remaining
     * deadline grows to 15s, landing at mono_base + 17s. */
    nx_timer_detect_clock_changes(&unit, &rt, mono_base + 2000000ULL,
                                  wall_base - 5);
    NX_CHECK_INT(rt.triggers[0].due, mono_base + 17000000ULL);
    NX_CHECK(rt.triggers[0].scheduled);
    NX_CHECK_INT(rt.triggers[0].calendar_wall, wall_base + 10);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_dst_change_triggers_activation);
    NX_RUN(nx_test_timezone_identity_failure_recovers);
    NX_RUN(nx_test_unit_active_uses_activation_time);
    NX_RUN(nx_test_stop_restart_uses_new_generation);
    NX_RUN(nx_test_calendar_rebase_on_wall_jump);
    NX_TEST_END();
}
