#include "nexora/environment/namespace.h"
#include "harness.h"

#include <stdio.h>
#include <stdlib.h>

static const char *nx_fixtures(void)
{
    const char *dir = getenv("NX_FIXTURES");
    return dir != NULL ? dir : "fixtures";
}

static void nx_test_pid_namespace_init_inode(void)
{
    bool is_init = false;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/host-systemd", nx_fixtures());
    NX_CHECK_INT(nx_namespace_pid_init(root, &is_init), NX_STATUS_DETECTED);
    NX_CHECK(is_init);

    (void)snprintf(root, sizeof(root), "%s/container-docker", nx_fixtures());
    NX_CHECK_INT(nx_namespace_pid_init(root, &is_init), NX_STATUS_DETECTED);
    NX_CHECK(!is_init);

    (void)snprintf(root, sizeof(root), "%s/empty", nx_fixtures());
    NX_CHECK_INT(nx_namespace_pid_init(root, &is_init), NX_STATUS_NOT_DETECTED);
    NX_CHECK(!is_init);
}
static void nx_test_parse_ns_link(void)
{
    unsigned long inode = 0;
    nx_status status = NX_STATUS_ERROR;

    NX_CHECK_INT(nx_parse_ns_link("pid:[4026532395]", &inode, &status), NX_OK);
    NX_CHECK_INT(inode, 4026532395UL);
    NX_CHECK_INT(status, NX_STATUS_DETECTED);

    NX_CHECK_INT(nx_parse_ns_link("mnt:[4026532396]\n", &inode, &status), NX_OK);
    NX_CHECK_INT(inode, 4026532396UL);

    NX_CHECK_INT(nx_parse_ns_link("pid:[abc]", &inode, &status), NX_ERR_PARSE);
    NX_CHECK_INT(status, NX_STATUS_UNKNOWN);
    NX_CHECK_INT(nx_parse_ns_link("pid:", &inode, &status), NX_ERR_PARSE);
    NX_CHECK_INT(nx_parse_ns_link("pid:[]", &inode, &status), NX_ERR_PARSE);
}

static void nx_test_kind_names(void)
{
    NX_CHECK_STR(nx_namespace_kind_name(NX_NS_PID), "pid");
    NX_CHECK_STR(nx_namespace_kind_name(NX_NS_MOUNT), "mnt");
    NX_CHECK_STR(nx_namespace_kind_name(NX_NS_USER), "user");
    NX_CHECK_STR(nx_namespace_kind_name(NX_NS_CGROUP), "cgroup");
}

static void nx_test_detect_fixture_unreadable(void)
{
    nx_namespace_info info;
    const char *root = "/nonexistent-nexora-fixture-root";

    NX_CHECK_INT(nx_namespace_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_INACCESSIBLE);
    NX_CHECK_INT(info.readable, 0);
    NX_CHECK_INT(info.pid_isolation_status, NX_STATUS_INACCESSIBLE);
    NX_CHECK(info.evidence.count > 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_parse_ns_link);
    NX_RUN(nx_test_pid_namespace_init_inode);
    NX_RUN(nx_test_kind_names);
    NX_RUN(nx_test_detect_fixture_unreadable);
    NX_TEST_END();
}
