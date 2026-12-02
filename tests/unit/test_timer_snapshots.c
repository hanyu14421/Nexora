#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"
#include "../../src/service/manager_internal.h"
#include "../../src/timer/timer-internal.h"

static size_t trigger_index(const nx_timers *timers, nx_timer_trigger_kind kind);

static bool setup_timer_snapshot(nx_manager *mgr, nx_timers *timers, const char *root)
{
    nx_manager_init(mgr);
    char service[] = "[Service]\nType=simple\nExecStart=/bin/true\nRestart=no\n";
    char timer[] = "[Timer]\nOnUnitActiveSec=5s\nOnUnitInactiveSec=5s\n"
                   "AccuracySec=0\nUnit=one\n";
    nx_unit_diag diag;

    if (!nx_tmp_write(root, "one.service", service) ||
        !nx_tmp_write(root, "one.timer", timer) ||
        nx_manager_load_dir(mgr, root, &diag) != NX_OK ||
        (nx_timers_init(timers), false) ||
        nx_timers_load_dir(timers, root, &diag) != NX_OK) {
        return false;
    }
    return true;
}

static void nx_test_start_snapshot_arms_initial_stopped(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    size_t inactive;

    if (!nx_tmp_make(root, sizeof(root), "timersnapshotstopped")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(inactive != SIZE_MAX);
    NX_CHECK(timers.runtimes[0].triggers[inactive].scheduled);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_start_snapshot_does_not_arm_failed_before_running(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_service *svc;
    size_t inactive;

    if (!nx_tmp_make(root, sizeof(root), "timersnapshotfailed")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "test failed"));
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(inactive != SIZE_MAX);
    NX_CHECK(!timers.runtimes[0].triggers[inactive].scheduled);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_start_snapshot_ignores_old_run_after_new_start_failure(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_service *svc;
    size_t inactive;

    if (!nx_tmp_make(root, sizeof(root), "timersnapshotoldrun")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "first start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "first run"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "first exit"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "second start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "second start failed"));
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(inactive != SIZE_MAX);
    NX_CHECK(!timers.runtimes[0].triggers[inactive].scheduled);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_start_snapshot_arms_after_real_run_exit(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_service *svc;
    nx_service_observation obs;
    size_t inactive;

    if (!nx_tmp_make(root, sizeof(root), "timersnapshotrealexit")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "test run"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "test exit"));
    NX_CHECK(nx_manager_service_observation(&mgr, "one", &obs));
    NX_CHECK_INT(obs.last_run_exit_seq, obs.last_inactive_seq);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(inactive != SIZE_MAX);
    NX_CHECK(timers.runtimes[0].triggers[inactive].scheduled);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_failed_start_after_old_run_does_not_arm_inactive(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_service *svc;
    nx_service_observation obs;
    size_t inactive;

    if (!nx_tmp_make(root, sizeof(root), "timersnapshotfailexit")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "test run"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "test exit"));
    /* A later STARTING -> FAILED edge is not a run exit, even though it is
     * newer than the historical RUNNING transition. */
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test restart"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "test start failed"));
    NX_CHECK(nx_manager_service_observation(&mgr, "one", &obs));
    NX_CHECK(obs.last_run_exit_seq != obs.last_inactive_seq);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(inactive != SIZE_MAX);
    NX_CHECK(!timers.runtimes[0].triggers[inactive].scheduled);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_missing_service_clears_old_unit_deadlines(void)
{
    nx_timer_unit unit;
    nx_timer_runtime rt;
    nx_manager mgr;

    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.service, sizeof(unit.service), "removed");
    unit.trigger_count = 2;
    unit.triggers[0].kind = NX_TIMER_TRIGGER_UNIT_ACTIVE;
    unit.triggers[1].kind = NX_TIMER_TRIGGER_UNIT_INACTIVE;
    memset(&rt, 0, sizeof(rt));
    rt.triggers[0].scheduled = true;
    rt.triggers[1].scheduled = true;
    rt.active_observed = true;
    nx_manager_init(&mgr);
    nx_timer_observe_service(&mgr, &unit, &rt, 1000000ULL, 1000000ULL, 1000000ULL);
    NX_CHECK(!rt.triggers[0].scheduled);
    NX_CHECK(!rt.triggers[1].scheduled);
    NX_CHECK(!rt.active_observed);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


static size_t trigger_index(const nx_timers *timers, nx_timer_trigger_kind kind)
{
    for (size_t j = 0; j < timers->units[0].trigger_count; j++) {
        if (timers->units[0].triggers[j].kind == kind) {
            return j;
        }
    }
    return SIZE_MAX;
}

static void nx_test_fresh_snapshot_rearms_unit_active(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_runtime rt;
    nx_service *svc;
    size_t active;

    if (!nx_tmp_make(root, sizeof(root), "timersnapshotfresh")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "already starting"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "already active"));
    memset(&rt, 0, sizeof(rt));
    active = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_ACTIVE);
    NX_CHECK(active != SIZE_MAX);
    nx_timer_observe_service(&mgr, &timers.units[0], &rt,
                             1000000ULL, 1000000ULL, 2000000ULL);
    NX_CHECK(rt.have_service_state);
    NX_CHECK(rt.triggers[active].scheduled);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_persistent_future_stamp_does_not_rewind(void)
{
    nx_timer_unit unit;
    nx_timer_runtime rt;
    nx_unit_diag diag;
    time_t wall_now = (time_t)1699959600; /* 2023-11-14 11:00:00 UTC */
    time_t stamp = wall_now + 5400;       /* 12:30:00, ahead of the wall clock */
    time_t next_day_noon = (time_t)1700049600;

    memset(&unit, 0, sizeof(unit));
    memset(&rt, 0, sizeof(rt));
    unit.persistent = true;
    unit.trigger_count = 1;
    unit.triggers[0].kind = NX_TIMER_TRIGGER_CALENDAR;
    NX_CHECK_INT(nx_calendar_parse("*-*-* 12:00:00 UTC", &unit.triggers[0].calendar,
                                  &diag), NX_OK);
    rt.have_last_trigger = true;
    rt.last_trigger_wall = stamp;

    nx_timer_schedule_calendar(&unit, &rt, 0, 1000000ULL, wall_now);
    NX_CHECK(rt.triggers[0].scheduled);
    /* The 12:00 occurrence is before the persisted 12:30 trigger, so it must
     * not be armed again; the next valid occurrence is tomorrow at noon. */
    NX_CHECK_INT(rt.triggers[0].calendar_wall, next_day_noon);
    NX_CHECK(rt.triggers[0].calendar_wall > stamp);
}

static void nx_test_wall_stamp_never_goes_backwards(void)
{
    char root[256];
    char state[256];
    char stamp[320];
    nx_timers timers;
    time_t now = 900;

    if (!nx_tmp_make(root, sizeof(root), "timerwall") ||
        !nx_tmp_make(state, sizeof(state), "timerwallstate")) {
        NX_CHECK(false);
        return;
    }
    nx_timers_init(&timers);
    nx_timers_set_state_dir(&timers, state);
    timers.unit_count = 1;
    (void)snprintf(timers.units[0].name, sizeof(timers.units[0].name), "wall");
    timers.units[0].persistent = true;
    timers.runtimes[0].have_last_trigger = true;
    timers.runtimes[0].last_trigger_wall = 1000;
    (void)snprintf(stamp, sizeof(stamp), "%s/wall.stamp", state);
    NX_CHECK(nx_timer_stamp_write(&timers, &timers.units[0], 1000));
    NX_CHECK_INT(nx_timer_commit_after_start(&timers, &timers.units[0],
                                             &timers.runtimes[0], NX_OK, 1000, now), 1);
    NX_CHECK_INT(timers.runtimes[0].last_trigger_wall, 1000);
    NX_CHECK_INT(timers.runtimes[0].commit_wall, 1000);
    {
        FILE *f = fopen(stamp, "r");
        long long value = -1;
        if (f != NULL && fscanf(f, "%lld", &value) != 1) {
            value = -1;
        }
        if (f != NULL) {
            (void)fclose(f);
        }
        NX_CHECK_INT(value, 1000);
    }
}

static void nx_test_stamp_path_fifo_does_not_block(void)
{
    char root[256];
    char state[256];
    char stamp[320];
    nx_timers timers;
    nx_timer_unit unit;
    time_t value = 0;

    if (!nx_tmp_make(root, sizeof(root), "timerstampfifo") ||
        !nx_tmp_make(state, sizeof(state), "timerstampfifostate")) {
        NX_CHECK(false);
        return;
    }
    nx_timers_init(&timers);
    nx_timers_set_state_dir(&timers, state);
    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "fifo");
    (void)snprintf(stamp, sizeof(stamp), "%s/fifo.stamp", state);
    NX_CHECK(mkfifo(stamp, 0600) == 0);
    /* O_NONBLOCK + S_ISREG check: a FIFO at the stamp path is malformed, not
     * a reason to wedge the Timer poll waiting for a writer. */
    NX_CHECK_INT(nx_timer_stamp_read(&timers, &unit, &value), NX_STAMP_INVALID);
    NX_CHECK(unlink(stamp) == 0);
}

static void nx_test_timezone_identity_fifo_does_not_block(void)
{
    char root[256];
    char localtime_path[320];
    char timezone_path[320];
    uint64_t identity = 0;

    if (!nx_tmp_make(root, sizeof(root), "timertzfifo")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(localtime_path, sizeof(localtime_path), "%s/localtime", root);
    (void)snprintf(timezone_path, sizeof(timezone_path), "%s/timezone", root);
    NX_CHECK(mkfifo(localtime_path, 0600) == 0);
    NX_CHECK(nx_timer_timezone_identity_at(localtime_path, timezone_path, &identity) == false);
    NX_CHECK(unlink(localtime_path) == 0);
}

static void nx_test_starting_stall_is_diagnostic_only(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_service *svc;

    if (!nx_tmp_make(root, sizeof(root), "timerstall")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "stuck start"));
    /* Bind the Manager's STARTING round to a deterministic monotonic
     * baseline, then feed observations against that same baseline. */
    svc->state_since_ms = 1000ULL;
    nx_timer_observe_service(&mgr, &timers.units[0], &timers.runtimes[0],
                             1000000ULL, 1000000ULL, 1000000ULL);
    NX_CHECK(timers.runtimes[0].startup_stall_baseline_valid);
    NX_CHECK_INT(timers.runtimes[0].startup_stall_baseline_ms, 1000);
    NX_CHECK(!timers.runtimes[0].startup_stall_reported);
    nx_timer_observe_service(&mgr, &timers.units[0], &timers.runtimes[0],
                             1000000ULL, 1000000ULL,
                             (1000ULL + NX_TIMER_STARTUP_STALL_MS) * 1000ULL);
    NX_CHECK(timers.runtimes[0].startup_stall_reported);
    /* The state is still governed by the Manager; the Timer does not stop or
     * release the STARTING owner just because it reported the stall. */
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_STARTING);

    /* Zero means the baseline is unavailable; a future timestamp can be a
     * fresh transition observed against a stale mono_now. Neither may report
     * or retain a previous stall clock. */
    svc->state_since_ms = 0;
    nx_timer_observe_service(&mgr, &timers.units[0], &timers.runtimes[0],
                             1000000ULL, 1000000ULL, 2000000ULL);
    NX_CHECK(!timers.runtimes[0].startup_stall_baseline_valid);
    NX_CHECK(!timers.runtimes[0].startup_stall_reported);
    svc->state_since_ms = 2001ULL;
    nx_timer_observe_service(&mgr, &timers.units[0], &timers.runtimes[0],
                             1000000ULL, 1000000ULL, 2000000ULL);
    NX_CHECK(!timers.runtimes[0].startup_stall_baseline_valid);
    NX_CHECK(!timers.runtimes[0].startup_stall_reported);

    /* A new valid STARTING baseline starts a fresh watchdog, not the old one. */
    svc->state_since_ms = 500ULL;
    nx_timer_observe_service(&mgr, &timers.units[0], &timers.runtimes[0],
                             1000000ULL, 1000000ULL, 2000000ULL);
    NX_CHECK(timers.runtimes[0].startup_stall_baseline_valid);
    NX_CHECK_INT(timers.runtimes[0].startup_stall_baseline_ms, 500);
    NX_CHECK(!timers.runtimes[0].startup_stall_reported);

    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "started"));
    nx_timer_observe_service(&mgr, &timers.units[0], &timers.runtimes[0],
                             1000000ULL, 1000000ULL, 3000000ULL);
    NX_CHECK(!timers.runtimes[0].startup_stall_baseline_valid);
    NX_CHECK(!timers.runtimes[0].startup_stall_reported);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "test cleanup"));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_timers_stop_requires_manager_close(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_producer_ref first;
    nx_timer_producer_ref second;

    if (!nx_tmp_make(root, sizeof(root), "timerstopclose")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    NX_CHECK(timers.runtimes[0].producer_registered);
    first = timers.runtimes[0].producer;
    /* A normal Timer stop must not silently discard producer generations. */
    NX_CHECK_INT(nx_timers_stop(&timers), NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK(!timers.started);
    NX_CHECK(!timers.runtimes[0].producer_registered);
    NX_CHECK_INT(nx_timers_stop(&timers), NX_OK);

    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    second = timers.runtimes[0].producer;
    NX_CHECK_INT(second.producer_id, first.producer_id);
    NX_CHECK_INT(second.producer_incarnation != first.producer_incarnation, true);
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_accepted_stamp_retry_never_resubmits(void)
{
    char root[256];
    char state[320];
    char stamp[384];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_runtime *rt;

    if (!nx_tmp_make(root, sizeof(root), "timerstampretry")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(mkdir(state, 0700) == 0);
    NX_CHECK(setup_timer_snapshot(&mgr, &timers, root));
    nx_timers_set_state_dir(&timers, state);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    rt = &timers.runtimes[0];
    rt->commit_pending = true;
    rt->commit_accepted = true;
    rt->commit_wall = 1000;
    rt->commit_retry_ms = 0;

    /* A directory at the stamp path forces the write to fail. The accepted
     * occurrence must remain pending without creating a second Manager job. */
    (void)snprintf(stamp, sizeof(stamp), "%s/one.stamp", state);
    NX_CHECK(mkdir(stamp, 0700) == 0);
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 0, &(nx_timer_event){0}), NX_OK);
    NX_CHECK(rt->commit_pending);
    NX_CHECK(rt->commit_accepted);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);

    NX_CHECK(rmdir(stamp) == 0);
    rt->commit_retry_ms = 0;
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 0, &(nx_timer_event){0}), NX_OK);
    NX_CHECK(!rt->commit_pending);
    NX_CHECK(!rt->commit_accepted);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0);
    {
        FILE *f = fopen(stamp, "r");
        char line[64] = "";
        NX_CHECK(f != NULL);
        if (f != NULL) {
            NX_CHECK(fgets(line, sizeof(line), f) != NULL);
            NX_CHECK_INT(atoi(line), 1000);
            NX_CHECK(fclose(f) == 0);
        }
    }
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_start_snapshot_arms_initial_stopped);
    NX_RUN(nx_test_start_snapshot_does_not_arm_failed_before_running);
    NX_RUN(nx_test_start_snapshot_ignores_old_run_after_new_start_failure);
    NX_RUN(nx_test_start_snapshot_arms_after_real_run_exit);
    NX_RUN(nx_test_failed_start_after_old_run_does_not_arm_inactive);
    NX_RUN(nx_test_missing_service_clears_old_unit_deadlines);
    NX_RUN(nx_test_fresh_snapshot_rearms_unit_active);
    NX_RUN(nx_test_persistent_future_stamp_does_not_rewind);
    NX_RUN(nx_test_wall_stamp_never_goes_backwards);
    NX_RUN(nx_test_accepted_stamp_retry_never_resubmits);
    NX_RUN(nx_test_stamp_path_fifo_does_not_block);
    NX_RUN(nx_test_timezone_identity_fifo_does_not_block);
    NX_RUN(nx_test_starting_stall_is_diagnostic_only);
    NX_RUN(nx_test_timers_stop_requires_manager_close);
    NX_TEST_END();
}
