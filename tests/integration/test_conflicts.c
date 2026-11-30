#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "nexora/service/manager.h"
#include "nexora/service/process.h"
#include "../../src/service/manager_internal.h"

static bool deny_reload_reap(void)
{
    return false;
}

/* A Conflicts= stop that does not reach a released state must abort the start
 * plan instead of letting the two mutually exclusive units overlap. */
static void nx_test_conflicts_stop_failure_blocks_start(void)
{
    nx_manager_init(&mgr);
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *a;
    nx_service *b;
    nx_error start_err;

    if (!nx_tmp_make(root, sizeof(root), "conflictdeny")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n");
    NX_CHECK(nx_tmp_write(root, "a.service", body));
    (void)snprintf(body, sizeof(body),
                   "[Unit]\nConflicts=a\n[Service]\nType=simple\n"
                   "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n");
    NX_CHECK(nx_tmp_write(root, "b.service", body));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "a"), NX_OK);
    a = nx_manager_find(&mgr, "a");
    NX_CHECK(a != NULL && a->has_proc);

    /* Make A's stop path provably fail: its reload helper cannot be reaped. */
    NX_CHECK_INT(nx_proc_spawn("/bin/true", &a->reload, 1000), NX_OK);
    a->reload_active = true;
    nx_mgr_set_reload_reap_hook(deny_reload_reap);

    start_err = nx_manager_start(&mgr, "b");
    NX_CHECK_INT(start_err != NX_OK, true);
    b = nx_manager_find(&mgr, "b");
    NX_CHECK(b != NULL);
    NX_CHECK_INT(nx_lifecycle_state(&b->life), NX_SERVICE_STOPPED);
    NX_CHECK(!b->has_proc);
    /* A is left STOPPING with its process still supervised: neither overlap nor
     * release happened, so it still owns the conflict. */
    NX_CHECK(nx_lifecycle_state(&a->life) != NX_SERVICE_STOPPED);
    NX_CHECK(a->has_proc);
    NX_CHECK(strstr(nx_manager_error_message(&mgr), "conflicting unit") != NULL);

    /* A is now STOPPING with a live process group; a second attempt must not
     * treat "not RUNNING" as released and skip it. */
    NX_CHECK_INT(nx_manager_start(&mgr, "b") != NX_OK, true);
    NX_CHECK_INT(nx_lifecycle_state(&a->life) != NX_SERVICE_STOPPED, true);
    NX_CHECK(a->has_proc);

    /* Once the conflicting stop can complete again, the start must work. */
    nx_mgr_set_reload_reap_hook(NULL);
    a->reload_active = false;
    nx_proc_reap(&a->reload);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_manager_stop(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}



/* Runtime-context start must not synchronously wait for the conflicting unit
 * to stop. The request is accepted, the stop runs through normal poll jobs,
 * and the start is resumed after the conflict releases. */
static void nx_test_conflicts_start_is_async_in_poll(void)
{
    nx_manager_init(&mgr);
    char root[256];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *a;
    nx_service *b;
    struct timespec before;
    struct timespec after;
    long us;

    if (!nx_tmp_make(root, sizeof(root), "conflictasync")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "a.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'trap \"\" TERM; sleep 30'\n"
                          "TimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "b.service",
                          "[Unit]\nConflicts=a\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    if (nx_manager_count(&mgr) < 2) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "a"), NX_OK);
    a = nx_manager_find(&mgr, "a");
    b = nx_manager_find(&mgr, "b");
    NX_CHECK(a != NULL && b != NULL);
    NX_CHECK_INT(nx_lifecycle_state(&a->life), NX_SERVICE_RUNNING);

    mgr.in_poll = true;
    (void)clock_gettime(CLOCK_MONOTONIC, &before);
    NX_CHECK_INT(nx_manager_start_async(&mgr, "b", NX_ACTIVATION_EXPLICIT), NX_OK);
    (void)clock_gettime(CLOCK_MONOTONIC, &after);
    mgr.in_poll = false;
    us = (after.tv_sec - before.tv_sec) * 1000000L +
         (after.tv_nsec - before.tv_nsec) / 1000L;
    NX_CHECK(us < 200000L);
    NX_CHECK(b->conflict_start_pending);

    {
        size_t i;
        for (i = 0; i < 500 && nx_lifecycle_state(&b->life) != NX_SERVICE_RUNNING; i++) {
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)nx_manager_poll(&mgr, 0);
            (void)nanosleep(&ts, NULL);
        }
    }
    NX_CHECK_INT(nx_lifecycle_state(&a->life), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_lifecycle_state(&b->life), NX_SERVICE_RUNNING);
    NX_CHECK(!b->conflict_start_pending);
    NX_CHECK(b->has_proc);
    NX_CHECK_INT(nx_manager_stop(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* start_all builds one plan containing both ends of a Conflicts= pair. That
 * plan can never be valid: reject it before any unit is spawned, instead of
 * starting the first and failing on the second. */
static void nx_test_conflicts_reject_plan_with_both_units(void)
{
    nx_manager_init(&mgr);
    char root[256];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *a;
    nx_service *b;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "conflictplan")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "a.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "b.service",
                          "[Unit]\nConflicts=a\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    if (nx_manager_count(&mgr) < 2) {
        return;
    }
    err = nx_manager_start_all(&mgr);
    NX_CHECK_INT(err != NX_OK, true);
    a = nx_manager_find(&mgr, "a");
    b = nx_manager_find(&mgr, "b");
    NX_CHECK(a != NULL && b != NULL);
    NX_CHECK_INT(nx_lifecycle_state(&a->life), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_lifecycle_state(&b->life), NX_SERVICE_STOPPED);
    NX_CHECK(!a->has_proc && !b->has_proc);
    NX_CHECK(strstr(nx_manager_error_message(&mgr), "conflicting units") != NULL);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_conflicts_stop_failure_blocks_start);
    NX_RUN(nx_test_conflicts_start_is_async_in_poll);
    NX_RUN(nx_test_conflicts_reject_plan_with_both_units);
    NX_TEST_END();
}
