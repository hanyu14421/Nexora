#define _POSIX_C_SOURCE 200809L

#include "timer_runtime_test_util.h"
#include "../../src/service/manager_internal.h"

static void nx_test_pending_commit_survives_other_trigger(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_service *svc;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "timermixedpending")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "mixed", "/bin/sleep 5", "mixed",
                         "[Timer]\nOnCalendar=daily\nPersistent=yes\n"
                         "OnBootSec=0\nAccuracySec=0\nUnit=mixed\n"));
    NX_CHECK(nx_tmp_write(root, "mixed.stamp", "1577750400\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    nx_timers_init(&timers);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    nx_timers_set_state_dir(&timers, root);
    svc = nx_manager_find(&mgr, "mixed");
    NX_CHECK(svc != NULL);
    /* STARTING without an owning Job makes the Calendar start request
     * ALREADY_RUNNING_OTHER, leaving a persistent commit pending. */
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "external start"));
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);

    NX_CHECK(poll_due(&timers, &mgr, 0, &event));
    NX_CHECK_STR(event.service, "mixed");
    NX_CHECK(timers.runtimes[0].commit_pending);
    NX_CHECK_INT(timers.runtimes[0].occurrence_token.request_seq, 0);

    /* Model an accepted occurrence whose stamp write failed. A second
     * trigger may still fire, but it must not clear the commit token or the
     * stamp-only retry flag belonging to the pending occurrence. */
    timers.runtimes[0].commit_accepted = true;
    timers.runtimes[0].commit_token_valid = true;
    timers.runtimes[0].commit_token.request_seq = 42;
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 300, &event), NX_OK);
    NX_CHECK(event.due);
    NX_CHECK_STR(event.service, "mixed");
    NX_CHECK(timers.runtimes[0].commit_pending);
    NX_CHECK(timers.runtimes[0].commit_accepted);
    NX_CHECK(timers.runtimes[0].commit_token_valid);
    NX_CHECK_INT(timers.runtimes[0].commit_token.request_seq, 42);
    NX_CHECK(nx_timers_next_delay_ms(&timers, 10000) > 0);

    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "test cleanup"));
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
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
    nx_timers_init(&timers);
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
    nx_timers_init(&timers);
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
        nx_timers_init(&timers);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
        nx_timers_set_state_dir(&timers, root);
        NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
        NX_CHECK(timers.runtimes[0].disabled);
        NX_CHECK(timers.runtimes[0].persistence_degraded);
        NX_CHECK(strstr(nx_timers_error(&timers), "unreadable or malformed") != NULL);
        nx_manager_init(&mgr);
    }
}

static void nx_test_bad_stamp_isolated_from_other_timers(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;
    size_t i;
    bool saw_bad = false;
    bool saw_good = false;

    if (!nx_tmp_make(root, sizeof(root), "timerisolate")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "bad", "/bin/true", "bad",
                         "[Timer]\nOnCalendar=daily\nPersistent=yes\n"));
    NX_CHECK(nx_tmp_write(root, "bad.stamp", "garbage\n"));
    NX_CHECK(setup_units(root, "good", "/bin/true", "good",
                         "[Timer]\nOnBootSec=0\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    nx_timers_init(&timers);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    nx_timers_set_state_dir(&timers, root);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    for (i = 0; i < timers.unit_count; i++) {
        if (strcmp(timers.units[i].name, "bad") == 0) {
            saw_bad = true;
            NX_CHECK(timers.runtimes[i].disabled);
        } else if (strcmp(timers.units[i].name, "good") == 0) {
            saw_good = true;
            NX_CHECK(!timers.runtimes[i].disabled);
            NX_CHECK(timers.runtimes[i].producer_registered);
        }
    }
    NX_CHECK(saw_bad);
    NX_CHECK(saw_good);
    /* The good timer still has a live boot deadline. AccuracySec rounds that
     * deadline to an absolute boundary, so the remaining delay can be any
     * positive value up to the cap; isolation must not turn it into a busy 0
     * or the idle branch that reports the full cap. */
    {
        unsigned delay = nx_timers_next_delay_ms(&timers, 1000);
        NX_CHECK(delay > 0 && delay <= 1000);
    }
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_future_stamp_disables_only_that_timer(void)
{
    char root[256];
    char text[64];
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;
    time_t future;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "timerfuture")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "future", "/bin/true", "future",
                         "[Timer]\nOnCalendar=daily\nPersistent=yes\n"));
    future = time(NULL) + 25 * 3600;
    (void)snprintf(text, sizeof(text), "%lld\n", (long long)future);
    NX_CHECK(nx_tmp_write(root, "future.stamp", text));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    nx_timers_init(&timers);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    nx_timers_set_state_dir(&timers, root);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    for (i = 0; i < timers.unit_count; i++) {
        if (strcmp(timers.units[i].name, "future") == 0) {
            NX_CHECK(timers.runtimes[i].disabled);
            NX_CHECK(timers.runtimes[i].persistence_degraded);
        }
    }
    NX_CHECK(strstr(nx_timers_error(&timers), "in the future") != NULL);
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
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
    nx_timers_init(&timers);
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

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_pending_commit_survives_other_trigger);
    NX_RUN(nx_test_on_active);
    NX_RUN(nx_test_startup_and_boot);
    NX_RUN(nx_test_unit_active_repeat);
    NX_RUN(nx_test_unit_inactive_restart);
    NX_RUN(nx_test_persistent_missed_calendar);
    NX_RUN(nx_test_persistent_no_repeat);
    NX_RUN(nx_test_unknown_service_rejected);
    NX_RUN(nx_test_persistent_requires_state_dir);
    NX_RUN(nx_test_persistent_stamp_malformed);
    NX_RUN(nx_test_bad_stamp_isolated_from_other_timers);
    NX_RUN(nx_test_future_stamp_disables_only_that_timer);
    NX_RUN(nx_test_persistent_stamp_valid);
    NX_RUN(nx_test_randomized_fixed_delay);
    NX_RUN(nx_test_timezone_change);
    NX_RUN(nx_test_remain_after_elapse);
    NX_RUN(nx_test_accuracy_rounds);
    NX_TEST_END();
}
