#include "nexora/common/io.h"

#include <stdio.h>
#include <stdlib.h>

#include "harness.h"

static const char *nx_fixtures(void)
{
    const char *dir = getenv("NX_FIXTURES");
    return dir != NULL ? dir : "fixtures";
}

static void nx_test_read_reports_truncation(void)
{
    char tiny[32];
    size_t len = 0;
    bool truncated = false;

    NX_CHECK_INT(nx_io_read_file(nx_fixtures(), "/container-docker/proc/self/status",
                                 tiny, sizeof(tiny), &len),
                 NX_ERR_OVERFLOW);
    NX_CHECK(!truncated);
    NX_CHECK_INT(nx_io_read_file_ex(nx_fixtures(), "/container-docker/proc/self/status",
                                    tiny, sizeof(tiny), &len, &truncated),
                 NX_OK);
    NX_CHECK(truncated);
}

static void nx_test_read_and_lookup(void)
{
    char text[2048];
    char value[NX_VALUE_MAX];
    size_t len = 0;

    NX_CHECK_INT(nx_io_read_file(nx_fixtures(), "/host-systemd/etc/os-release", text,
                                 sizeof(text), &len),
                 NX_OK);
    NX_CHECK(len > 0);
    NX_CHECK_INT(nx_io_lookup_keyvalue(text, "ID", value, sizeof(value)), NX_OK);
    NX_CHECK_STR(value, "ubuntu");
    NX_CHECK_INT(nx_io_lookup_keyvalue(text, "VERSION_CODENAME", value, sizeof(value)), NX_OK);
    NX_CHECK_STR(value, "jammy");
    NX_CHECK_INT(nx_io_lookup_keyvalue(text, "MISSING", value, sizeof(value)), NX_ERR_NOT_FOUND);
    NX_CHECK_INT(nx_io_read_file(nx_fixtures(), "/does-not-exist", text, sizeof(text), &len),
                 NX_ERR_NOT_FOUND);
}

static void nx_test_first_line(void)
{
    char line[64];

    NX_CHECK_INT(nx_io_read_first_line(nx_fixtures(), "/host-systemd/proc/1/comm", line,
                                       sizeof(line)),
                 NX_OK);
    NX_CHECK_STR(line, "systemd");
}

static void nx_test_environ_lookup(void)
{
    char value[NX_VALUE_MAX];

    NX_CHECK_INT(nx_io_lookup_environ(nx_fixtures(), "/container-docker/proc/1/environ",
                                      "container", value, sizeof(value)),
                 NX_ERR_NOT_FOUND);
    NX_CHECK_INT(nx_io_lookup_environ(nx_fixtures(), "/nested-docker/proc/1/environ",
                                      "container", value, sizeof(value)),
                 NX_OK);
    NX_CHECK_STR(value, "docker");
    NX_CHECK_INT(nx_io_lookup_environ(nx_fixtures(), "/nested-docker/proc/1/environ",
                                      "KUBERNETES_SERVICE_HOST", value, sizeof(value)),
                 NX_OK);
    NX_CHECK_STR(value, "10.0.0.1");
    NX_CHECK_INT(nx_io_lookup_environ(nx_fixtures(), "/shared/missing", "PATH", value,
                                      sizeof(value)),
                 NX_ERR_NOT_FOUND);
}

static void nx_test_probe_exists(void)
{
    char root[512];

    (void)snprintf(root, sizeof(root), "%s/container-docker", nx_fixtures());
    NX_CHECK_INT(nx_io_probe_exists(root, "/.dockerenv"), NX_STATUS_DETECTED);
    NX_CHECK_INT(nx_io_probe_exists(root, "/not-there"), NX_STATUS_NOT_DETECTED);
    NX_CHECK_INT(nx_io_probe_exists(root, NULL), NX_STATUS_ERROR);
    NX_CHECK(nx_io_exists(root, "/.dockerenv"));
    NX_CHECK(!nx_io_exists(root, "/not-there"));
}

static void nx_test_nspid_depth(void)
{
    char text[2048];

    NX_CHECK_INT(nx_io_read_file(nx_fixtures(), "/container-docker/proc/self/status", text,
                                 sizeof(text), NULL),
                 NX_OK);
    NX_CHECK_INT(nx_io_nspid_depth(text), 2);
    NX_CHECK_INT(nx_io_read_file(nx_fixtures(), "/nested-docker/proc/self/status", text,
                                 sizeof(text), NULL),
                 NX_OK);
    NX_CHECK_INT(nx_io_nspid_depth(text), 3);
    NX_CHECK_INT(nx_io_nspid_depth("Name:\tx\nUid:\t0\t0\t0\t0\n"), 0);
}

static void nx_test_status_field(void)
{
    char text[2048];
    char value[NX_VALUE_MAX];

    NX_CHECK_INT(nx_io_read_file(nx_fixtures(), "/host-systemd/proc/self/status", text,
                                 sizeof(text), NULL),
                 NX_OK);
    NX_CHECK_INT(nx_io_lookup_status_field(text, "CapEff", value, sizeof(value)), NX_OK);
    NX_CHECK_STR(value, "000001ffffffffff");
    NX_CHECK_INT(nx_io_lookup_status_field(text, "Uid", value, sizeof(value)), NX_OK);
    NX_CHECK_STR(value, "0\t0\t0\t0");
    NX_CHECK_INT(nx_io_lookup_status_field(text, "Nope", value, sizeof(value)),
                 NX_ERR_NOT_FOUND);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_read_reports_truncation);
    NX_RUN(nx_test_read_and_lookup);
    NX_RUN(nx_test_first_line);
    NX_RUN(nx_test_environ_lookup);
    NX_RUN(nx_test_probe_exists);
    NX_RUN(nx_test_nspid_depth);
    NX_RUN(nx_test_status_field);
    NX_TEST_END();
}
