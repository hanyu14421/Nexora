/* Behaviour test: a lack of observable evidence must never become a host
 * claim, and an inaccessible fixture tree must degrade to Unknown. */
#include "nexora/environment/detect.h"
#include "harness.h"

#include <stdio.h>
#include <stdlib.h>

static const char *nx_fixtures(void)
{
    const char *dir = getenv("NX_FIXTURES");
    return dir != NULL ? dir : "fixtures";
}

static void nx_test_empty_tree_is_unknown(void)
{
    nx_environment env;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/empty", nx_fixtures());
    NX_CHECK_INT(nx_environment_detect(&env, root), NX_OK);
    NX_CHECK_INT(env.host.environment, NX_EXECUTION_UNKNOWN);
    NX_CHECK(env.host.status != NX_STATUS_DETECTED);
    NX_CHECK_INT(env.container.status, NX_STATUS_UNKNOWN);
    NX_CHECK(!env.container.suspected || env.container.type != NX_CONTAINER_NONE);
}

static void nx_test_missing_tree_is_unknown(void)
{
    nx_environment env;

    NX_CHECK_INT(nx_environment_detect(&env, "/nonexistent-nexora-root"), NX_OK);
    NX_CHECK_INT(env.host.environment, NX_EXECUTION_UNKNOWN);
    NX_CHECK_INT(env.namespaces.status, NX_STATUS_INACCESSIBLE);
    NX_CHECK_INT(env.cgroup.version, NX_CGROUP_VERSION_UNKNOWN);
    NX_CHECK_INT(env.distro.status, NX_STATUS_UNKNOWN);
    NX_CHECK(env.partial);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_empty_tree_is_unknown);
    NX_RUN(nx_test_missing_tree_is_unknown);
    NX_TEST_END();
}
