#define _POSIX_C_SOURCE 200809L

#include "timer_runtime_test_util.h"

static bool write_service_only(const char *root, const char *name)
{
    char file[96];
    char text[256];

    (void)snprintf(file, sizeof(file), "%s.service", name);
    (void)snprintf(text, sizeof(text),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 5\n"
                   "TimeoutStopSec=2\nRestart=no\n");
    return nx_tmp_write(root, file, text);
}

static void nx_test_manager_remove_rejects_live_producer(void)
{
    char root[256];
    char replacement[256];
    nx_manager mgr;
    nx_timers timers;
    nx_timer_producer_ref old_producer;
    nx_timer_producer_ref new_producer;
    nx_start_request_token token = {0};
    nx_start_request_result result;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "timerremove") ||
        !nx_tmp_make(replacement, sizeof(replacement), "timerremove2")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "a", "/bin/sleep 5", "a",
                         "[Timer]\nOnActiveSec=3600\nAccuracySec=0\nUnit=a\n"));
    NX_CHECK(write_service_only(replacement, "b"));
    if (!prepare(&mgr, &timers, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(timers.runtimes[0].producer_registered);
    old_producer = timers.runtimes[0].producer;

    /* Removing/replacing the Manager lifetime while a Timer producer is live
     * must fail atomically: the old service and producer stay intact. */
    NX_CHECK_INT(nx_manager_load_dir(&mgr, replacement, &diag), NX_ERR_CONFLICT);
    NX_CHECK(nx_manager_find(&mgr, "a") != NULL);
    NX_CHECK(nx_manager_find(&mgr, "b") == NULL);
    NX_CHECK(timers.runtimes[0].producer_registered);

    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK(!timers.runtimes[0].producer_registered);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, replacement, &diag), NX_OK);
    NX_CHECK(nx_manager_find(&mgr, "a") == NULL);
    NX_CHECK(nx_manager_find(&mgr, "b") != NULL);

    /* The old Timer still names the deleted service; a fresh load/start must
     * fail closed instead of binding to an unrelated active lifetime. */
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_ERR_NOT_FOUND);
    NX_CHECK(!timers.runtimes[0].producer_registered);

    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK(nx_manager_find(&mgr, "a") != NULL);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    NX_CHECK_INT(nx_timers_start(&timers, &mgr), NX_OK);
    NX_CHECK(timers.runtimes[0].producer_registered);
    {
        nx_timer_event event;
        NX_CHECK(!poll_due(&timers, &mgr, 0, &event));
    }
    new_producer = timers.runtimes[0].producer;
    NX_CHECK_INT(new_producer.producer_id, old_producer.producer_id);
    NX_CHECK(new_producer.manager_incarnation != old_producer.manager_incarnation);

    /* Neither an old start request nor an old close may touch the new
     * generation. */
    NX_CHECK_INT(nx_manager_start_request(&mgr, &old_producer, "a", NX_ACTIVATION_TIMER,
                                          &token, &result), NX_ERR_NOT_FOUND);
    NX_CHECK_INT(nx_manager_timer_producers_close(&mgr, &old_producer, 1), NX_ERR_NOT_FOUND);
    NX_CHECK(timers.runtimes[0].producer_registered);
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_manager_remove_rejects_live_producer);
    NX_TEST_END();
}
