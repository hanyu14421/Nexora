#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "nexora/service/process.h"
#include "../../src/service/manager_internal.h"
#include "../../src/service/process_internal.h"

static int load_one(nx_manager *mgr, const char *root, const char *name, const char *body,
                    nx_unit_diag *diag)
{
    nx_manager_init(mgr);
    char file[96];
    char text[1024];

    (void)snprintf(file, sizeof(file), "%s.service", name);
    (void)snprintf(text, sizeof(text), "%s", body);
    if (!nx_tmp_write(root, file, text)) {
        return 0;
    }
    return nx_manager_load_dir(mgr, root, diag) == NX_OK;
}

static int cleanup_fail_budget;

static nx_error cleanup_once_fails(void)
{
    if (cleanup_fail_budget > 0) {
        cleanup_fail_budget = 0;
        return NX_ERR_IO;
    }
    return NX_OK;
}

static void nx_test_exec_stop_cleanup_failure_retained(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    struct timespec ts = {0, 50 * 1000 * 1000};
    char reason[256];

    if (!nx_tmp_make(root, sizeof(root), "execstopclean")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecStop=/bin/true\nTimeoutStopSec=5\n");
    NX_CHECK(load_one(&mgr, root, "clean", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "clean"), NX_OK);
    svc = nx_manager_find(&mgr, "clean");
    NX_CHECK(svc != NULL);
    nx_proc_init(&svc->exec_stop);
    NX_CHECK_INT(nx_proc_spawn("/bin/sleep 30", &svc->exec_stop, 5000u), NX_OK);
    if (svc->exec_stop.containment == NULL) {
        /* Cooperative /proc fallback has no cgroup directory to fail. */
        (void)nx_proc_signal(&svc->exec_stop, SIGKILL);
        NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
        NX_SKIP("containment unavailable; cleanup failure injection not run");
        return;
    }
    svc->exec_stop_active = true;
    svc->exec_stop_ran = true;
    svc->exec_stop_kill_sent = false;
    svc->exec_stop_deadline_ms = nx_mgr_now_ms();
    (void)nx_lifecycle_transition(&svc->life, NX_SERVICE_STOPPING, nx_mgr_now_ms(),
                                  "test ExecStop cleanup failure");
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK(svc->exec_stop_kill_sent);
    NX_CHECK(svc->exec_stop_active);
    (void)nanosleep(&ts, NULL);
    cleanup_fail_budget = 1;
    nx_proc_set_cleanup_hook(cleanup_once_fails);
    (void)nx_manager_poll(&mgr, 0);
    nx_proc_set_cleanup_hook(NULL);
    NX_CHECK(svc->exec_stop_active);
    NX_CHECK(svc->exec_stop.containment != NULL);
    NX_CHECK_INT(nx_manager_state(&mgr, "clean"), NX_SERVICE_STOPPING);
    NX_CHECK(nx_lifecycle_reason(&svc->life, reason, sizeof(reason)));
    NX_CHECK(strstr(reason, "containment cleanup failed") != NULL);
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK(!svc->exec_stop_active);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_exec_stop_cleanup_failure_retained);
    NX_TEST_END();
}
