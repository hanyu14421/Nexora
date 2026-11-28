#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "nexora/check/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void fixtures(const char *tail, char *out, size_t cap)
{
    const char *root = getenv("NX_FIXTURES");

    if (root == NULL) {
        root = "tests/fixtures";
    }
    (void)snprintf(out, cap, "%s/%s", root, tail);
}

static bool report_has(const nx_check_report *report, nx_check_severity severity,
                       const char *needle)
{
    size_t i;

    for (i = 0; i < report->count; i++) {
        if ((severity < 0 || report->issues[i].severity == severity) &&
            strstr(report->issues[i].message, needle) != NULL) {
            return true;
        }
    }
    return false;
}

static void nx_test_valid_directory_is_clean(void)
{
    static nx_check_report report;
    char dir[512];

    fixtures("verify/ok", dir, sizeof(dir));
    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    NX_CHECK_INT(report.files, 4);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 0);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_WARNING), 0);
    NX_CHECK_INT(nx_check_exit_code(&report, false), 0);
    NX_CHECK_INT(nx_check_exit_code(&report, true), 0);
}

static void nx_test_broken_directory_reports_every_class(void)
{
    static nx_check_report report;
    char dir[512];

    fixtures("verify/bad", dir, sizeof(dir));
    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    NX_CHECK_INT(report.files, 9);
    NX_CHECK(nx_check_count(&report, NX_CHECK_ERROR) >= 5);
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "ordering cycle"));
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "no unit file in this directory"));
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "references itself"));
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "Required and Conflicted"));
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "ListenStream"));
    /* Service= defaults to the unit name, so a socket without a matching
     * .service unit is a cross-unit error, not a missing-directive error. */
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "has no .service unit in this directory"));
    NX_CHECK_INT(nx_check_exit_code(&report, false), 1);
    NX_CHECK_INT(report.suppressed, 0);
}

static void nx_test_single_file_and_unknown_type(void)
{
    static nx_check_report report;
    char file[512];

    fixtures("verify/ok/web.service", file, sizeof(file));
    nx_check_report_init(&report);
    nx_check_file(&report, file);
    NX_CHECK_INT(report.files, 1);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 0);

    nx_check_report_init(&report);
    nx_check_file(&report, "/tmp/nexora-check-target.conf");
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 1);
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "unsupported unit type"));
}

static void nx_test_missing_directory_and_exec_unverified(void)
{
    static nx_check_report report;
    char file[512];

    nx_check_report_init(&report);
    nx_check_dir(&report, "/tmp/nexora-check-does-not-exist");
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 1);
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "cannot open unit directory"));

    /* A missing absolute ExecStart path is unverified, not a pass and not an
     * error: another host may legitimately provide it. */
    (void)snprintf(file, sizeof(file), "/tmp/nx-check-ghost-%ld.service", (long)getpid());
    {
        const char *target = "/tmp/nexora-check-ghost";
        FILE *f = fopen(file, "w");
        NX_CHECK(f != NULL);
        if (f != NULL) {
            (void)fprintf(f, "[Service]\nExecStart=%s --serve\n", target);
            (void)close((int)0), (void)fclose(f);
        }
    }
    nx_check_report_init(&report);
    nx_check_file(&report, file);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_UNVERIFIED), 1);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 0);
    NX_CHECK_INT(nx_check_exit_code(&report, false), 0);
    NX_CHECK_INT(nx_check_exit_code(&report, true), 0);
    (void)remove(file);
}

static void nx_test_report_renderings(void)
{
    static nx_check_report report;
    char dir[512];
    char path[128];
    FILE *out;

    fixtures("verify/bad", dir, sizeof(dir));
    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    (void)snprintf(path, sizeof(path), "/tmp/nx-check-report-%ld.txt", (long)getpid());
    out = fopen(path, "w");
    NX_CHECK(out != NULL);
    if (out != NULL) {
        nx_check_print_text(&report, out);
        (void)fclose(out);
    }
    out = fopen(path, "r");
    NX_CHECK(out != NULL);
    if (out != NULL) {
        char line[512];
        bool saw_summary = false;
        bool saw_severity = false;
        while (fgets(line, sizeof(line), out) != NULL) {
            if (strstr(line, "summary:") != NULL) {
                saw_summary = true;
            }
            if (strstr(line, "[error]") != NULL) {
                saw_severity = true;
            }
        }
        NX_CHECK(saw_summary);
        NX_CHECK(saw_severity);
        (void)fclose(out);
    }
    (void)remove(path);

    out = fopen(path, "w");
    NX_CHECK(out != NULL);
    if (out != NULL) {
        nx_check_print_json(&report, out);
        (void)fclose(out);
    }
    out = fopen(path, "r");
    NX_CHECK(out != NULL);
    if (out != NULL) {
        char line[1024];
        bool saw_unit_section = false;
        bool saw_summary = false;

        while (fgets(line, sizeof(line), out) != NULL) {
            if (strstr(line, "\"section\":\"Unit\"") != NULL) {
                saw_unit_section = true;
            }
            if (strncmp(line, "{\"summary\":", 11) == 0) {
                saw_summary = true;
            }
        }
        NX_CHECK(saw_unit_section);
        NX_CHECK(saw_summary);
        (void)fclose(out);
    }
    (void)remove(path);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_valid_directory_is_clean);
    NX_RUN(nx_test_broken_directory_reports_every_class);
    NX_RUN(nx_test_single_file_and_unknown_type);
    NX_RUN(nx_test_missing_directory_and_exec_unverified);
    NX_RUN(nx_test_report_renderings);
    NX_TEST_END();
}
