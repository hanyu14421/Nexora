#include "nexora/environment/detect.h"
#include "harness.h"

#include <stdio.h>
#include <stdlib.h>

static const char *nx_fixtures(void)
{
    const char *dir = getenv("NX_FIXTURES");
    return dir != NULL ? dir : "fixtures";
}

static void nx_test_aggregate_host_fixture(void)
{
    nx_environment env;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/host-systemd", nx_fixtures());
    NX_CHECK_INT(nx_environment_detect(&env, root), NX_OK);
    NX_CHECK_INT(env.host.environment, NX_EXECUTION_HOST);
    NX_CHECK_INT(env.container.status, NX_STATUS_NOT_DETECTED);
    NX_CHECK_STR(env.distro.id, "ubuntu");
    NX_CHECK_STR(env.init.name, "systemd");
    NX_CHECK(env.init.is_host_init);
    NX_CHECK_INT(env.architecture.status, NX_STATUS_DETECTED);
    NX_CHECK_INT(env.kernel.status, NX_STATUS_DETECTED);
    NX_CHECK(env.summary.count > 0);
    NX_CHECK(env.partial); /* namespace links absent from the fixture tree */
}

static void nx_test_aggregate_empty_fixture(void)
{
    nx_environment env;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/empty", nx_fixtures());
    NX_CHECK_INT(nx_environment_detect(&env, root), NX_OK);
    NX_CHECK_INT(env.host.environment, NX_EXECUTION_UNKNOWN);
    NX_CHECK_INT(env.container.status, NX_STATUS_UNKNOWN);
    NX_CHECK_INT(env.cgroup.version, NX_CGROUP_VERSION_UNKNOWN);
    NX_CHECK_INT(env.namespaces.status, NX_STATUS_INACCESSIBLE);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_aggregate_host_fixture);
    NX_RUN(nx_test_aggregate_empty_fixture);
    NX_TEST_END();
}
