#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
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

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_start_snapshot_arms_initial_stopped);
    NX_RUN(nx_test_start_snapshot_does_not_arm_failed_before_running);
    NX_RUN(nx_test_start_snapshot_ignores_old_run_after_new_start_failure);
    NX_RUN(nx_test_start_snapshot_arms_after_real_run_exit);
    NX_RUN(nx_test_missing_service_clears_old_unit_deadlines);
    NX_TEST_END();
}
