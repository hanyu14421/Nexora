#include "nexora/environment/distro.h"
#include "harness.h"

#include <stdio.h>
#include <stdlib.h>

static const char *nx_fixtures(void)
{
    const char *dir = getenv("NX_FIXTURES");
    return dir != NULL ? dir : "fixtures";
}

static void nx_test_parse_ubuntu(void)
{
    nx_distro_info info;
    const char *text = "PRETTY_NAME=\"Ubuntu 22.04.5 LTS\"\n"
                       "NAME=\"Ubuntu\"\n"
                       "VERSION_ID=\"22.04\"\n"
                       "VERSION_CODENAME=jammy\n"
                       "ID=ubuntu\n";

    NX_CHECK_INT(nx_distro_parse(text, "/etc/os-release", &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
    NX_CHECK_STR(info.id, "ubuntu");
    NX_CHECK_STR(info.version_id, "22.04");
    NX_CHECK_STR(info.version_codename, "jammy");
    NX_CHECK_STR(info.pretty_name, "Ubuntu 22.04.5 LTS");
    NX_CHECK_INT(info.confidence, NX_CONFIDENCE_HIGH);
    NX_CHECK_STR(info.source, "/etc/os-release");
}

static void nx_test_parse_alpine(void)
{
    nx_distro_info info;
    const char *text = "NAME=\"Alpine Linux\"\nID=alpine\nVERSION_ID=3.20.3\n"
                       "PRETTY_NAME=\"Alpine Linux v3.20\"\n";

    NX_CHECK_INT(nx_distro_parse(text, "/usr/lib/os-release", &info), NX_OK);
    NX_CHECK_STR(info.id, "alpine");
    NX_CHECK_STR(info.version_id, "3.20.3");
    NX_CHECK_STR(info.version_codename, "");
}

static void nx_test_parse_missing_id(void)
{
    nx_distro_info info;

    NX_CHECK_INT(nx_distro_parse("NAME=\"NoId\"\nVERSION_ID=1\n", "fixture", &info),
                 NX_ERR_PARSE);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
}

static void nx_test_detect_fixture(void)
{
    nx_distro_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/host-systemd", nx_fixtures());
    NX_CHECK_INT(nx_distro_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_DETECTED);
    NX_CHECK_STR(info.id, "ubuntu");
}

static void nx_test_detect_empty(void)
{
    nx_distro_info info;
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/empty", nx_fixtures());
    NX_CHECK_INT(nx_distro_detect(root, &info), NX_OK);
    NX_CHECK_INT(info.status, NX_STATUS_UNKNOWN);
    NX_CHECK(info.evidence.count > 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_parse_ubuntu);
    NX_RUN(nx_test_parse_alpine);
    NX_RUN(nx_test_parse_missing_id);
    NX_RUN(nx_test_detect_fixture);
    NX_RUN(nx_test_detect_empty);
    NX_TEST_END();
}
