#include "harness.h"

#include <string.h>

#include "nexora/service/manager.h"

static void nx_test_owns_pid_queries(void)
{
    nx_manager mgr;

    NX_CHECK(!nx_manager_owns_pid(NULL, 123));
    memset(&mgr, 0, sizeof(mgr));
    NX_CHECK(!nx_manager_owns_pid(&mgr, 0));
    NX_CHECK(!nx_manager_owns_pid(&mgr, 123));

    mgr.count = 1;
    mgr.services[0].has_proc = true;
    mgr.services[0].proc.pid = 123;
    NX_CHECK(nx_manager_owns_pid(&mgr, 123));
    NX_CHECK(!nx_manager_owns_pid(&mgr, 124));

    mgr.services[0].has_proc = false;
    mgr.services[0].exec_stop_active = true;
    mgr.services[0].exec_stop.pid = 200;
    NX_CHECK(nx_manager_owns_pid(&mgr, 200));

    mgr.services[0].exec_stop_active = false;
    mgr.services[0].reload_active = true;
    mgr.services[0].reload.pid = 300;
    NX_CHECK(nx_manager_owns_pid(&mgr, 300));

    mgr.instance_count = 1;
    mgr.instances[0].has_proc = true;
    mgr.instances[0].proc.pid = 400;
    NX_CHECK(nx_manager_owns_pid(&mgr, 400));
    NX_CHECK(!nx_manager_owns_pid(&mgr, 401));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_owns_pid_queries);
    NX_TEST_END();
}
