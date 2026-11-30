#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>

#include "nexora/service/manager.h"

static int write_unit(const char *root, const char *name, const char *requires)
{
    char file[96];
    char body[512];
    int n;

    n = snprintf(file, sizeof(file), "%s.service", name);
    if (n < 0 || (size_t)n >= sizeof(file)) {
        return 0;
    }
    n = snprintf(body, sizeof(body),
                 "[Unit]\n%s[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                 "TimeoutStopSec=2\n",
                 requires == NULL ? "" : requires);
    if (n < 0 || (size_t)n >= sizeof(body)) {
        return 0;
    }
    return nx_tmp_write(root, file, body);
}

static int load(nx_manager *mgr, const char *root)
{
    nx_unit_diag diag;

    nx_manager_init(mgr);

    return nx_manager_load_dir(mgr, root, &diag) == NX_OK;
}

static void nx_test_shared_dependency_not_stopped_while_needed(void)
{
    char root[256];
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "shared")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(write_unit(root, "shared", NULL));
    NX_CHECK(write_unit(root, "a", "Requires=shared\n"));
    NX_CHECK(write_unit(root, "b", "Requires=shared\n"));
    NX_CHECK(load(&mgr, root));
    NX_CHECK_INT(nx_manager_start(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "shared"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "a"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_start(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "b"), NX_SERVICE_RUNNING);

    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "a"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&mgr, "shared"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_active_requires(&mgr, "shared"), 1);

    NX_CHECK_INT(nx_manager_stop(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "b"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_active_requires(&mgr, "shared"), 0);
    NX_CHECK_INT(nx_manager_state(&mgr, "shared"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_explicit_dependency_is_a_lease(void)
{
    char root[256];
    nx_manager mgr;

    if (!nx_tmp_make(root, sizeof(root), "lease")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(write_unit(root, "shared", NULL));
    NX_CHECK(write_unit(root, "a", "Requires=shared\n"));
    NX_CHECK(write_unit(root, "b", "Requires=shared\n"));
    NX_CHECK(load(&mgr, root));
    NX_CHECK_INT(nx_manager_start(&mgr, "shared"), NX_OK);
    NX_CHECK(nx_manager_is_explicit(&mgr, "shared"));
    NX_CHECK_INT(nx_manager_start(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_manager_stop(&mgr, "a"), NX_OK);
    NX_CHECK_INT(nx_manager_stop(&mgr, "b"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "shared"), NX_SERVICE_RUNNING);
    NX_CHECK(nx_manager_is_explicit(&mgr, "shared"));
    NX_CHECK_INT(nx_manager_stop(&mgr, "shared"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "shared"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_shared_dependency_not_stopped_while_needed);
    NX_RUN(nx_test_explicit_dependency_is_a_lease);
    NX_TEST_END();
}
