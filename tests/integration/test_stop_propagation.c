#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>

#include "nexora/service/manager.h"
#include "nexora/service/process.h"
#include "../../src/service/manager_internal.h"

static bool deny_reload_reap(void)
{
    return false;
}

/* A Requires B. If A cannot release its resources, stop(B) must fail and B
 * must stay running: stopping the required service first would leave A
 * supervised but unable to reach its dependency. */
static void nx_test_stop_dependent_failure_blocks_target(void)
{
    nx_manager_init(&mgr);
    char root[256];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *a;
    nx_service *b;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "stopdepend")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "b.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "a.service",
                          "[Unit]\nRequires=b\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    a = nx_manager_find(&mgr, "a");
    b = nx_manager_find(&mgr, "b");
    NX_CHECK(a != NULL && b != NULL);
    NX_CHECK_INT(nx_manager_start(&mgr, "a"), NX_OK);
    NX_CHECK(a->has_proc && b->has_proc);

    /* Force A's stop to fail at its own cleanup stage. */
    NX_CHECK_INT(nx_proc_spawn("/bin/true", &a->reload, 1000), NX_OK);
    a->reload_active = true;
    nx_mgr_set_reload_reap_hook(deny_reload_reap);

    err = nx_manager_stop(&mgr, "b");
    NX_CHECK_INT(err != NX_OK, true);
    NX_CHECK_INT(nx_lifecycle_state(&b->life), NX_SERVICE_RUNNING);
    NX_CHECK(b->has_proc);
    NX_CHECK(nx_lifecycle_state(&a->life) != NX_SERVICE_STOPPED);
    NX_CHECK(strstr(nx_manager_error_message(&mgr), "dependent 'a'") != NULL);

    /* Once A can be cleaned up, the normal reverse order succeeds. */
    nx_mgr_set_reload_reap_hook(NULL);
    a->reload_active = false;
    nx_proc_reap(&a->reload);
    NX_CHECK_INT(nx_manager_stop(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_lifecycle_state(&a->life), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_lifecycle_state(&b->life), NX_SERVICE_STOPPED);
    NX_CHECK(!a->has_proc && !b->has_proc);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* Nested C Requires A Requires B. A's failure must stop the chain at A, so
 * C stays supervised and B never stops underneath it. */
static void nx_test_nested_stop_failure_blocks_chain(void)
{
    nx_manager_init(&mgr);
    char root[256];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *a;
    nx_service *b;
    nx_service *c;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "stopnested")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "b.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "a.service",
                          "[Unit]\nRequires=b\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK(nx_tmp_write(root, "c.service",
                          "[Unit]\nRequires=a\n[Service]\nType=simple\n"
                          "ExecStart=/bin/sleep 30\nTimeoutStopSec=1\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    a = nx_manager_find(&mgr, "a");
    b = nx_manager_find(&mgr, "b");
    c = nx_manager_find(&mgr, "c");
    NX_CHECK(a != NULL && b != NULL && c != NULL);
    NX_CHECK_INT(nx_manager_start(&mgr, "c"), NX_OK);

    NX_CHECK_INT(nx_proc_spawn("/bin/true", &c->reload, 1000), NX_OK);
    c->reload_active = true;
    nx_mgr_set_reload_reap_hook(deny_reload_reap);

    err = nx_manager_stop(&mgr, "b");
    NX_CHECK_INT(err != NX_OK, true);
    NX_CHECK_INT(nx_lifecycle_state(&b->life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_lifecycle_state(&a->life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_lifecycle_state(&c->life) != NX_SERVICE_STOPPED, true);

    nx_mgr_set_reload_reap_hook(NULL);
    c->reload_active = false;
    nx_proc_reap(&c->reload);
    NX_CHECK_INT(nx_manager_stop(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_lifecycle_state(&a->life), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_lifecycle_state(&b->life), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_lifecycle_state(&c->life), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_stop_dependent_failure_blocks_target);
    NX_RUN(nx_test_nested_stop_failure_blocks_chain);
    NX_TEST_END();
}
