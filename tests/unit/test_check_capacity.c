/* Directory capacity rule (issue #1 section 19, D6): the checker's unit
 * ceiling is the runtime ceiling, so an accepted directory always fits. */
#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"
#include "nexora/check/check.h"

#include <stdio.h>
#include <string.h>

static bool report_has(const nx_check_report *report, nx_check_severity severity,
                       const char *needle)
{
    size_t i;

    for (i = 0; i < report->count; i++) {
        if (report->issues[i].severity == severity &&
            strstr(report->issues[i].message, needle) != NULL) {
            return true;
        }
    }
    return false;
}

static void nx_test_unit_capacity_matches_runtime(void)
{
    static nx_check_report report;
    char dir[200];
    char name[64];
    int i;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "checkcap"));
    for (i = 0; i <= NX_CHECK_UNIT_MAX; i++) {
        (void)snprintf(name, sizeof(name), "u%02d.service", i);
        NX_CHECK(nx_tmp_write(dir, name, "[Service]\nExecStart=/bin/true\n"));
    }
    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "too many unit files"));
    NX_CHECK_INT(nx_check_exit_code(&report, false), 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_unit_capacity_matches_runtime);
    NX_TEST_END();
}
