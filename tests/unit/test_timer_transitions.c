#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>

#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"
#include "../../src/service/manager_internal.h"
#include "../../src/timer/timer-internal.h"

static void two_unit_triggers(nx_timer_unit *unit)
{
    memset(unit, 0, sizeof(*unit));
    unit->trigger_count = 2;
    unit->triggers[0].kind = NX_TIMER_TRIGGER_UNIT_ACTIVE;
    unit->triggers[0].offset_us = 2000000ULL;
    unit->triggers[1].kind = NX_TIMER_TRIGGER_UNIT_INACTIVE;
    unit->triggers[1].offset_us = 2000000ULL;
}

static void nx_test_start_failure_does_not_arm_inactive(void)
{
    nx_timer_unit unit;
    nx_timer_runtime rt;
    nx_service_transition transitions[2];

    two_unit_triggers(&unit);
    memset(&rt, 0, sizeof(rt));
    transitions[0].seq = 1;
    transitions[0].at_ms = 100;
    transitions[0].from = NX_SERVICE_STOPPED;
    transitions[0].to = NX_SERVICE_STARTING;
    transitions[1].seq = 2;
    transitions[1].at_ms = 200;
    transitions[1].from = NX_SERVICE_STARTING;
    transitions[1].to = NX_SERVICE_FAILED;

    nx_timer_apply_transitions(&unit, &rt, transitions, 2, 1000000ULL, 1000000ULL,
                               1000000ULL);
    NX_CHECK(!rt.triggers[0].scheduled);
    NX_CHECK(!rt.triggers[1].scheduled);
    NX_CHECK(!rt.active_observed);
}

static void nx_test_fast_run_arms_both_triggers(void)
{
    nx_timer_unit unit;
    nx_timer_runtime rt;
    nx_service_transition transitions[2];

    two_unit_triggers(&unit);
    memset(&rt, 0, sizeof(rt));
    transitions[0].seq = 1;
    transitions[0].at_ms = 100;
    transitions[0].from = NX_SERVICE_STARTING;
    transitions[0].to = NX_SERVICE_RUNNING;
    transitions[1].seq = 2;
    transitions[1].at_ms = 200;
    transitions[1].from = NX_SERVICE_RUNNING;
    transitions[1].to = NX_SERVICE_FAILED;

    nx_timer_apply_transitions(&unit, &rt, transitions, 2, 1000000ULL, 1000000ULL,
                               5000000ULL);
    NX_CHECK(rt.triggers[0].scheduled);
    NX_CHECK_INT(rt.triggers[0].due, 2100000ULL);
    NX_CHECK(rt.triggers[1].scheduled);
    NX_CHECK_INT(rt.triggers[1].due, 2200000ULL);
    NX_CHECK(!rt.active_observed);
}

static bool load_one(nx_manager *mgr, const char *root)
{
    nx_manager_init(mgr);
    char body[] = "[Service]\nType=simple\nExecStart=/bin/true\n";
    nx_unit_diag diag;

    if (!nx_tmp_write(root, "one.service", body)) {
        return false;
    }
    return nx_manager_load_dir(mgr, root, &diag) == NX_OK;
}

static void nx_test_manager_transition_log_bounded(void)
{
    char root[256];
    nx_manager mgr;
    nx_service *svc;
    nx_service_observation obs;
    nx_service_transition out[NX_SERVICE_TRANSITION_LOG];
    size_t count;
    bool lost = false;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "timerlog")) {
        NX_CHECK(false);
        return;
    }
    if (!load_one(&mgr, root)) {
        NX_CHECK(false);
        return;
    }
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    (void)nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "test reset");
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "test run"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "test fail"));
    NX_CHECK(nx_manager_service_observation(&mgr, "one", &obs));
    NX_CHECK_INT(obs.transition_seq, 3);
    NX_CHECK(obs.last_active_ms > 0);
    NX_CHECK(obs.last_inactive_ms == obs.state_since_ms);

    count = nx_manager_transitions_since(&mgr, "one", 0, out, 3, &lost);
    NX_CHECK_INT(count, 3);
    NX_CHECK(!lost);
    NX_CHECK_INT(out[0].to, NX_SERVICE_STARTING);
    NX_CHECK_INT(out[1].to, NX_SERVICE_RUNNING);
    NX_CHECK_INT(out[2].to, NX_SERVICE_FAILED);
    count = nx_manager_transitions_since(&mgr, "one", obs.transition_seq, out, 2, &lost);
    NX_CHECK_INT(count, 0);
    NX_CHECK(!lost);

    for (i = 0; i < NX_SERVICE_TRANSITION_LOG + 4; i += 4) {
        NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "ring reset"));
        NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "ring start"));
        NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "ring run"));
        NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "ring fail"));
    }
    count = nx_manager_transitions_since(&mgr, "one", 0, out, NX_SERVICE_TRANSITION_LOG,
                                         &lost);
    NX_CHECK_INT(count, NX_SERVICE_TRANSITION_LOG);
    NX_CHECK(lost);
    NX_CHECK(count > 0 && out[count - 1].seq == obs.transition_seq +
            NX_SERVICE_TRANSITION_LOG + 4);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static bool setup_timer(nx_manager *mgr, nx_timers *timers, const char *root)
{
    nx_manager_init(mgr);
    char service[] = "[Service]\nType=simple\nExecStart=/bin/true\nRestart=no\n";
    char timer[] = "[Timer]\nOnUnitActiveSec=5s\nOnUnitInactiveSec=5s\n"
                   "AccuracySec=0\nUnit=one\n";
    nx_unit_diag diag;

    if (!nx_tmp_write(root, "one.service", service) ||
        !nx_tmp_write(root, "one.timer", timer) ||
        nx_manager_load_dir(mgr, root, &diag) != NX_OK ||
        nx_timers_load_dir(timers, root, &diag) != NX_OK ||
        nx_timers_start(timers, mgr) != NX_OK) {
        return false;
    }
    /* Remove the initial inactive schedule so the test observes only the
     * transitions injected below. */
    for (size_t j = 0; j < timers->units[0].trigger_count; j++) {
        timers->runtimes[0].triggers[j].scheduled = false;
    }
    return true;
}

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

static void nx_test_transition_query_handles_max_after_sequence(void)
{
    char root[256];
    nx_manager mgr;
    nx_service_transition out[NX_SERVICE_TRANSITION_LOG];
    bool lost = true;
    size_t count;

    if (!nx_tmp_make(root, sizeof(root), "timerseqmax")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(load_one(&mgr, root));
    {
        nx_service *svc = nx_manager_find(&mgr, "one");
        NX_CHECK(svc != NULL);
        NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "sequence test"));
        /* Leave the synthetic service in a terminal state so shutdown does
         * not wait for a start operation that this unit test never launched. */
        NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "sequence test complete"));
    }
    count = nx_manager_transitions_since(&mgr, "one", UINT64_MAX, out,
                                         NX_SERVICE_TRANSITION_LOG, &lost);
    NX_CHECK_INT(count, 0);
    NX_CHECK(!lost);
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

static void nx_test_timer_ignores_start_failure_transition(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_service *svc;
    size_t active;
    size_t inactive;

    if (!nx_tmp_make(root, sizeof(root), "timerfailtrans")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer(&mgr, &timers, root));
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "test fail"));
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 0, &event), NX_OK);
    NX_CHECK(!event.due);
    active = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_ACTIVE);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(active != SIZE_MAX && inactive != SIZE_MAX);
    NX_CHECK(!timers.runtimes[0].triggers[active].scheduled);
    NX_CHECK(!timers.runtimes[0].triggers[inactive].scheduled);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_timer_consumes_fast_run_transitions(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_service *svc;
    nx_service_observation obs;
    size_t active;
    size_t inactive;

    if (!nx_tmp_make(root, sizeof(root), "timerfasttrans")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer(&mgr, &timers, root));
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "test run"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "test fail"));
    NX_CHECK(nx_manager_service_observation(&mgr, "one", &obs));
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 0, &event), NX_OK);
    NX_CHECK(!event.due);
    active = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_ACTIVE);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(active != SIZE_MAX && inactive != SIZE_MAX);
    NX_CHECK(timers.runtimes[0].triggers[active].scheduled);
    NX_CHECK_INT(timers.runtimes[0].triggers[active].due,
                 obs.last_active_ms * 1000ULL + 5000000ULL);
    NX_CHECK(timers.runtimes[0].triggers[inactive].scheduled);
    NX_CHECK_INT(timers.runtimes[0].triggers[inactive].due,
                 obs.last_inactive_ms * 1000ULL + 5000000ULL);
    NX_CHECK_INT(timers.runtimes[0].transition_cursor, obs.transition_seq);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* A timer accepted the start request, but the service fails in STARTING.
 * The old "arm_inactive_after_start" flag would arm OnUnitInactiveSec even
 * though the service never entered RUNNING. */
static void nx_test_start_failure_after_trigger_not_inactive(void)
{
    char root[256];
    char service[] = "[Lifecycle]\nKind=scripted\n[Service]\nExecStart=/bin/false\nRestart=no\n";
    char timer[] = "[Timer]\nOnActiveSec=10ms\nOnUnitInactiveSec=5s\n"
                   "AccuracySec=0\nUnit=one\n";
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_unit_diag diag;
    nx_service *svc;
    size_t inactive;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "timerfailafterstart")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    NX_CHECK(nx_tmp_write(root, "one.service", service));
    NX_CHECK(nx_tmp_write(root, "one.timer", timer));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    for (i = 0; i < timers.units[0].trigger_count; i++) {
        if (timers.units[0].triggers[i].kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
            timers.runtimes[0].triggers[i].scheduled = false;
        }
    }
    NX_CHECK(nx_timers_poll_async(&timers, &mgr, 1000, &event) == NX_OK && event.due);
    NX_CHECK_INT(event.error, NX_OK);
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    for (i = 0; i < 200 && nx_manager_state(&mgr, "one") != NX_SERVICE_FAILED; i++) {
        struct timespec ts = {0, 5 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        (void)nanosleep(&ts, NULL);
    }
    NX_CHECK_INT(nx_manager_state(&mgr, "one"), NX_SERVICE_FAILED);
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 0, &event), NX_OK);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(inactive != SIZE_MAX);
    NX_CHECK(!timers.runtimes[0].triggers[inactive].scheduled);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Two independently loaded timers must each consume the same manager
 * transitions without stealing them from the other. */
static void nx_test_multiple_timers_consume_same_transitions(void)
{
    char root[256];
    char service[] = "[Service]\nType=simple\nExecStart=/bin/true\nRestart=no\n";
    char timer_a[] = "[Timer]\nOnUnitInactiveSec=5s\nAccuracySec=0\nUnit=one\n";
    char timer_b[] = "[Timer]\nOnUnitInactiveSec=5s\nAccuracySec=0\nUnit=one\n";
    nx_manager mgr;
    nx_timers timers;
    nx_timer_event event;
    nx_unit_diag diag;
    nx_service *svc;
    nx_service_observation obs;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "timermulti")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    NX_CHECK(nx_tmp_write(root, "one.service", service));
    NX_CHECK(nx_tmp_write(root, "a.timer", timer_a));
    NX_CHECK(nx_tmp_write(root, "b.timer", timer_b));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    NX_CHECK_INT(timers.unit_count, 2);
    for (i = 0; i < timers.unit_count; i++) {
        for (size_t j = 0; j < timers.units[i].trigger_count; j++) {
            timers.runtimes[i].triggers[j].scheduled = false;
        }
    }
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "test run"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_FAILED, "test fail"));
    NX_CHECK(nx_manager_service_observation(&mgr, "one", &obs));
    NX_CHECK_INT(nx_timers_poll(&timers, &mgr, 0, &event), NX_OK);
    NX_CHECK(!event.due);
    for (i = 0; i < timers.unit_count; i++) {
        size_t j;
        bool inactive_scheduled = false;
        NX_CHECK(timers.runtimes[i].transition_cursor == obs.transition_seq);
        for (j = 0; j < timers.units[i].trigger_count; j++) {
            if (timers.units[i].triggers[j].kind == NX_TIMER_TRIGGER_UNIT_INACTIVE &&
                timers.runtimes[i].triggers[j].scheduled) {
                inactive_scheduled = true;
            }
        }
        NX_CHECK(inactive_scheduled);
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_lost_history_does_not_replay_old_inactive_after_running(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_service *svc;
    nx_timer_runtime *rt;
    size_t active;
    size_t inactive;
    size_t i;
    uint64_t newest = NX_SERVICE_TRANSITION_LOG + 38u;

    if (!nx_tmp_make(root, sizeof(root), "timerlostorder")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer(&mgr, &timers, root));
    svc = nx_manager_find(&mgr, "one");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test start"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "test run"));

    /* Model a long transition history where the most recent inactive event
     * predates the retained ring, while the newest event is RUNNING. */
    svc->transition_seq = newest;
    svc->last_inactive_ms = 900;
    svc->last_inactive_seq = 2;
    svc->last_active_ms = 1000;
    svc->last_active_seq = newest;
    svc->transition_next = (size_t)(newest % NX_SERVICE_TRANSITION_LOG);
    for (i = 0; i < NX_SERVICE_TRANSITION_LOG; i++) {
        uint64_t seq = newest - NX_SERVICE_TRANSITION_LOG + 1u + i;
        size_t slot = (size_t)((seq - 1u) % NX_SERVICE_TRANSITION_LOG);
        svc->transitions[slot].seq = seq;
        svc->transitions[slot].at_ms = 900u + i;
        svc->transitions[slot].from = NX_SERVICE_STOPPED;
        svc->transitions[slot].to = NX_SERVICE_STARTING;
    }
    svc->transitions[(size_t)((newest - 1u) % NX_SERVICE_TRANSITION_LOG)].to =
        NX_SERVICE_RUNNING;

    rt = &timers.runtimes[0];
    nx_timer_observe_service(&mgr, &timers.units[0], rt, 1000000ULL,
                             1000000ULL, 5000000ULL);
    active = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_ACTIVE);
    inactive = trigger_index(&timers, NX_TIMER_TRIGGER_UNIT_INACTIVE);
    NX_CHECK(active != SIZE_MAX && inactive != SIZE_MAX);
    NX_CHECK(rt->active_observed);
    NX_CHECK(rt->triggers[active].scheduled);
    /* The missed inactive event still gets its deadline, but it must not
     * overwrite the newer RUNNING state reconstructed from sequence order. */
    NX_CHECK(rt->triggers[inactive].scheduled);
    NX_CHECK_INT(rt->observed_active_seq, newest);
    NX_CHECK_INT(rt->observed_inactive_seq, 2);
    NX_CHECK_INT(rt->transition_cursor, newest);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_manager_reinitialization_resets_timer_cursor(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;
    nx_timer_runtime *rt;
    uint64_t old_incarnation;

    if (!nx_tmp_make(root, sizeof(root), "timerincarnation")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_timer(&mgr, &timers, root));
    rt = &timers.runtimes[0];
    old_incarnation = rt->service_incarnation;
    for (size_t i = 0; i < timers.units[0].trigger_count; i++) {
        if (timers.units[0].triggers[i].kind == NX_TIMER_TRIGGER_UNIT_ACTIVE ||
            timers.units[0].triggers[i].kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
            rt->triggers[i].scheduled = true;
        }
    }

    /* Directory loading resets manager storage; only do this after the
     * previous manager lifetime has been cleanly shut down. */
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    nx_timer_observe_service(&mgr, &timers.units[0], rt, 1000000ULL,
                             1000000ULL, 2000000ULL);
    NX_CHECK(rt->service_incarnation != old_incarnation);
    NX_CHECK_INT(rt->transition_cursor, 0);
    NX_CHECK(!rt->active_observed);
    for (size_t i = 0; i < timers.units[0].trigger_count; i++) {
        if (timers.units[0].triggers[i].kind == NX_TIMER_TRIGGER_UNIT_ACTIVE ||
            timers.units[0].triggers[i].kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
            NX_CHECK(!rt->triggers[i].scheduled);
        }
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_start_failure_does_not_arm_inactive);
    NX_RUN(nx_test_fast_run_arms_both_triggers);
    NX_RUN(nx_test_manager_transition_log_bounded);
    NX_RUN(nx_test_timer_ignores_start_failure_transition);
    NX_RUN(nx_test_timer_consumes_fast_run_transitions);
    NX_RUN(nx_test_start_failure_after_trigger_not_inactive);
    NX_RUN(nx_test_multiple_timers_consume_same_transitions);
    NX_RUN(nx_test_lost_history_does_not_replay_old_inactive_after_running);
    NX_RUN(nx_test_manager_reinitialization_resets_timer_cursor);
    NX_RUN(nx_test_start_snapshot_arms_initial_stopped);
    NX_RUN(nx_test_start_snapshot_does_not_arm_failed_before_running);
    NX_RUN(nx_test_start_snapshot_ignores_old_run_after_new_start_failure);
    NX_RUN(nx_test_start_snapshot_arms_after_real_run_exit);
    NX_RUN(nx_test_missing_service_clears_old_unit_deadlines);
    NX_RUN(nx_test_transition_query_handles_max_after_sequence);
    NX_TEST_END();
}
