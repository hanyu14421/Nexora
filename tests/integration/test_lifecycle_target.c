#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "nexora/service/manager.h"
#include "../../src/service/manager_internal.h"

static bool wait_state(nx_manager *mgr, const char *name, nx_service_state want)
{
    size_t i;

    for (i = 0; i < 300; i++) {
        (void)nx_manager_poll(mgr, 0);
        if (nx_manager_state(mgr, name) == want) {
            return true;
        }
        {
            struct timespec ts = {0, 10 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return nx_manager_state(mgr, name) == want;
}

/* A start accepted while STOPPING is a target, not an error and not a state
 * jump: the stop completes first, then the queued target starts the unit. */
static void nx_test_start_queued_behind_stop(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_service *svc;

    if (!nx_tmp_make(root, sizeof(root), "target-start")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=1\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    svc = nx_mgr_find_service(&mgr, "app");
    NX_CHECK(svc != NULL);

    /* Drive the observable transition window without a real process. */
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test starting"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "test running"));
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STOPPING, "test stopping"));
    NX_CHECK_INT(nx_lifecycle_target(&svc->life), NX_TARGET_STARTED);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    NX_CHECK(svc->start_queued);
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_STOPPING);
    NX_CHECK_INT(nx_lifecycle_target(&svc->life), NX_TARGET_STARTED);

    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STOPPED, "test stopped"));
    NX_CHECK_INT(nx_lifecycle_target(&svc->life), NX_TARGET_STARTED);
    NX_CHECK(wait_state(&mgr, "app", NX_SERVICE_RUNNING));
    NX_CHECK(!svc->start_queued);
    NX_CHECK_INT(nx_lifecycle_target(&svc->life), NX_TARGET_STARTED);
    NX_CHECK(svc->activation_sources & NX_ACTIVATION_EXPLICIT);

    NX_CHECK_INT(nx_manager_stop(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_lifecycle_target(&svc->life), NX_TARGET_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Stop accepted while STARTING records target=stopped and is applied after
 * the start transition finishes; it must not report a fake STOPPED early. */
static void nx_test_stop_queued_behind_start(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;
    nx_service *svc;

    if (!nx_tmp_make(root, sizeof(root), "target-stop")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=1\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    svc = nx_mgr_find_service(&mgr, "app");
    NX_CHECK(svc != NULL);
    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_STARTING, "test starting"));

    NX_CHECK_INT(nx_manager_stop(&mgr, "app"), NX_OK);
    NX_CHECK(svc->stop_queued);
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_STARTING);
    NX_CHECK_INT(nx_lifecycle_target(&svc->life), NX_TARGET_STOPPED);

    NX_CHECK(nx_mgr_set_state(svc, NX_SERVICE_RUNNING, "test running"));
    NX_CHECK(wait_state(&mgr, "app", NX_SERVICE_STOPPED));
    NX_CHECK(!svc->stop_queued);
    NX_CHECK_INT(nx_lifecycle_target(&svc->life), NX_TARGET_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_start_queued_behind_stop);
    NX_RUN(nx_test_stop_queued_behind_start);
    NX_TEST_END();
}
