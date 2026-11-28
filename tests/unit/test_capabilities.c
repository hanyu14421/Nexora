#include "nexora/environment/capabilities.h"
#include "harness.h"

static void nx_test_parse_root(void)
{
    nx_capability_info info;
    const char *text = "Name:\tsystemd\nUid:\t0\t0\t0\t0\nGid:\t0\t0\t0\t0\n"
                       "CapInh:\t0000000000000000\n"
                       "CapPrm:\t000001ffffffffff\n"
                       "CapEff:\t000001ffffffffff\n"
                       "CapBnd:\t000001ffffffffff\n";

    NX_CHECK_INT(nx_capability_parse_status(text, &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
    NX_CHECK(info.identity_known);
    NX_CHECK_INT(info.uid, 0);
    NX_CHECK_INT(info.euid, 0);
    NX_CHECK_INT(info.gid, 0);
    NX_CHECK_STR(info.effective, "000001ffffffffff");
    NX_CHECK(!info.effective_empty);
    NX_CHECK(info.name_count > 0);
    NX_CHECK(info.names_total >= info.name_count);
}

static void nx_test_parse_unprivileged(void)
{
    nx_capability_info info;
    const char *text = "Uid:\t1000\t1000\t1000\t1000\nGid:\t1000\t1000\t1000\t1000\n"
                       "CapPrm:\t0000000000000000\nCapEff:\t0000000000000000\n"
                       "CapBnd:\t000001ffffffffff\n";

    NX_CHECK_INT(nx_capability_parse_status(text, &info), NX_OK);
    NX_CHECK_INT(info.uid, 1000);
    NX_CHECK_INT(info.euid, 1000);
    NX_CHECK(info.effective_empty);
    NX_CHECK(info.permitted_empty);
    NX_CHECK(!info.bounding_empty);
    NX_CHECK_INT(info.name_count, 0);
}

static void nx_test_capability_names(void)
{
    NX_CHECK_STR(nx_capability_name(0), "CAP_CHOWN");
    NX_CHECK_STR(nx_capability_name(21), "CAP_SYS_ADMIN");
    NX_CHECK_STR(nx_capability_name(40), "CAP_CHECKPOINT_RESTORE");
    NX_CHECK_STR(nx_capability_name(41), "CAP_UNKNOWN");
}

static void nx_test_detect_missing(void)
{
    nx_capability_info info;

    NX_CHECK_INT(nx_capability_detect("/nonexistent-nexora-fixture-root", &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_NOT_DETECTED);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_parse_root);
    NX_RUN(nx_test_parse_unprivileged);
    NX_RUN(nx_test_capability_names);
    NX_RUN(nx_test_detect_missing);
    NX_TEST_END();
}
