#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"

static bool wait_state(nx_manager *mgr, const char *name, nx_service_state want)
{
    size_t i;

    for (i = 0; i < 400; i++) {
        (void)nx_manager_poll(mgr, 0);
        if (nx_manager_state(mgr, name) == want) {
            return true;
        }
        {
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return nx_manager_state(mgr, name) == want;
}

/* A scripted unit is ready only after its start command exits 0; it stays
 * active with no supervised process, and ExecStop runs at teardown. */
static void nx_test_scripted_ready_and_stop(void)
{
    char root[256];
    char marker[300];
    char text[768];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "kind-scripted")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/stopped", root);
    (void)snprintf(text, sizeof(text),
                   "[Lifecycle]\nKind=scripted\n[Service]\n"
                   "ExecStart=/bin/sh -c 'sleep 0.15'\n"
                   "ExecStop=/bin/touch %s\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n", marker);
    NX_CHECK(nx_tmp_write(root, "setup.service", text));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "setup"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "setup"), NX_SERVICE_RUNNING);
    {
        const nx_service *svc = nx_manager_find_const(&mgr, "setup");
        NX_CHECK(svc != NULL && !svc->has_proc);
    }
    NX_CHECK_INT(nx_manager_stop(&mgr, "setup"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "setup"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(access(marker, F_OK), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Nonzero startup exit is a start failure, not a successfully active unit. */
static void nx_test_scripted_failure(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "kind-scripted-fail")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "setup.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "setup") != NX_OK, true);
    NX_CHECK_INT(nx_manager_state(&mgr, "setup"), NX_SERVICE_FAILED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Internal units are pure lifecycle anchors: no process, active until stop. */
static void nx_test_internal_kind(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "kind-internal")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "anchor.service",
                          "[Lifecycle]\nKind=internal\n[Unit]\nDescription=anchor\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "anchor"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "anchor"), NX_SERVICE_RUNNING);
    {
        const nx_service *svc = nx_manager_find_const(&mgr, "anchor");
        NX_CHECK(svc != NULL && !svc->has_proc);
    }
    NX_CHECK_INT(nx_manager_stop(&mgr, "anchor"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "anchor"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* A group is an aggregate: starting it starts its closure, stopping it
 * releases dependencies that have no other owner. */
static void nx_test_group_aggregation(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "kind-group")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "stack.service",
                          "[Lifecycle]\nKind=group\n[Unit]\nRequires=app\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "stack"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "stack"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_stop(&mgr, "stack"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "stack"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* A process that Requires a scripted unit starts only after that script has
 * exited 0, so readiness is ordered across kinds. */
static void nx_test_scripted_dependency_order(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "kind-order")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "prepare.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'sleep 0.2'\nTimeoutStartSec=2\n"));
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Unit]\nRequires=prepare\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    nx_manager_init(&mgr);
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "prepare"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_stop(&mgr, "app"), NX_OK);
    NX_CHECK(wait_state(&mgr, "prepare", NX_SERVICE_STOPPED));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_scripted_ready_and_stop);
    NX_RUN(nx_test_scripted_failure);
    NX_RUN(nx_test_internal_kind);
    NX_RUN(nx_test_group_aggregation);
    NX_RUN(nx_test_scripted_dependency_order);
    NX_TEST_END();
}
