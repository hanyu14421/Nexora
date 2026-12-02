#define _POSIX_C_SOURCE 200809L

#include "timer_runtime_test_util.h"

static void nx_test_load_while_started_is_rejected(void)
{
    char root[256];
    nx_manager mgr;
    nx_timers timers;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "timerreloadguard")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "app", "/bin/sleep 1", "app",
                         "[Timer]\nOnActiveSec=3600\nAccuracySec=0\nUnit=app\n"));
    NX_CHECK(prepare(&mgr, &timers, root));
    NX_CHECK(timers.started);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_ERR_CONFLICT);
    NX_CHECK(timers.started);
    NX_CHECK_INT(timers.unit_count, 1);
    NX_CHECK_STR(timers.units[0].name, "app");
    {
        nx_timer_event event;
        NX_CHECK(!poll_due(&timers, &mgr, 0, &event));
    }
    NX_CHECK_INT(nx_timers_stop_with_manager(&timers, &mgr), NX_OK);
    NX_CHECK_INT(nx_timers_load_dir(&timers, root, &diag), NX_OK);
    NX_CHECK_INT(timers.unit_count, 1);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_load_while_started_is_rejected);
    NX_TEST_END();
}
