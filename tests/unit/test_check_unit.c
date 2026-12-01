#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"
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
        if (report->issues[i].severity == severity &&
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
            (void)fclose(f);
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

/* Report capacity must never turn an error into a pass (issue #1, 19.D1). */
static void nx_test_suppressed_errors_still_fail(void)
{
    static nx_check_report report;
    int i;

    nx_check_report_init(&report);
    for (i = 0; i < NX_CHECK_ISSUE_MAX + 10; i++) {
        (void)nx_check_add(&report, NX_CHECK_ERROR, "units/x.service", i + 1, "x", "Unit",
                           "After", "synthetic error", "none");
    }
    NX_CHECK_INT(report.count, NX_CHECK_ISSUE_MAX);
    NX_CHECK(report.suppressed >= 10);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), NX_CHECK_ISSUE_MAX + 10);
    NX_CHECK_INT(nx_check_exit_code(&report, false), 1);
}

/* D3/D4/D5: dependency type, name aliasing and explicit-vs-default values. */
static void nx_test_semantic_rules(void)
{
    static nx_check_report report;
    char dir[200];

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "checkrules"));
    NX_CHECK(nx_tmp_write(dir, "db.service",
                          "[Service]\nExecStart=/bin/true\n"));
    /* Requires=db.timer while only db.service exists: a type error, not a pass. */
    NX_CHECK(nx_tmp_write(dir, "typed.service",
                          "[Unit]\nRequires=db.timer\n[Service]\nExecStart=/bin/true\n"));
    /* Requires=db and Conflicts=db.service name the same target. */
    NX_CHECK(nx_tmp_write(dir, "alias.service",
                          "[Unit]\nRequires=db\nConflicts=db.service\n"
                          "[Service]\nExecStart=/bin/true\n"));
    /* RestartSec is explicitly set while Restart=no makes it inert. */
    NX_CHECK(nx_tmp_write(dir, "restart.service",
                          "[Service]\nExecStart=/bin/true\nRestart=no\nRestartSec=1\n"));

    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "dependency type mismatch"));
    NX_CHECK(report_has(&report, NX_CHECK_ERROR, "Required and Conflicted"));
    NX_CHECK(report_has(&report, NX_CHECK_WARNING, "RestartSec is set"));
    /* The same file set is consistent for the restart warning only. */
    NX_CHECK(nx_check_count(&report, NX_CHECK_ERROR) >= 2);
}

static void nx_test_service_dependency_to_socket_is_linked(void)
{
    static nx_check_report report;
    char dir[256];

    if (!nx_tmp_make(dir, sizeof(dir), "checklink")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "web.socket",
                          "[Socket]\nListenStream=127.0.0.1:0\nService=web\n"));
    NX_CHECK(nx_tmp_write(dir, "web.service",
                          "[Service]\nExecStart=/bin/true\n"));
    NX_CHECK(nx_tmp_write(dir, "app.service",
                          "[Unit]\nRequires=web.socket\n[Service]\nExecStart=/bin/true\n"));
    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 0);
    NX_CHECK_INT(nx_check_exit_code(&report, false), 0);

    NX_CHECK(nx_tmp_write(dir, "app.service",
                          "[Unit]\nRequires=web.service\n[Service]\nExecStart=/bin/true\n"));
    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 0);
    NX_CHECK_INT(nx_check_exit_code(&report, false), 0);
}

static void nx_test_target_and_type_identity(void)
{
    static nx_check_report report;
    char dir[256];
    char path[512];

    if (!nx_tmp_make(dir, sizeof(dir), "checktarget")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "web.socket",
                          "[Socket]\nListenStream=127.0.0.1:0\nService=web\n"));
    /* Same stem but different type is not a self-reference. */
    NX_CHECK(nx_tmp_write(dir, "web.service",
                          "[Unit]\nRequires=web.socket\n"
                          "[Service]\nExecStart=/bin/true\n"));
    NX_CHECK(nx_tmp_write(dir, "bundle.target",
                          "[Unit]\nRequires=web.service\n"));
    NX_CHECK(nx_tmp_write(dir, "app.service",
                          "[Unit]\nRequires=bundle.target\n"
                          "[Service]\nExecStart=/bin/true\n"));
    NX_CHECK(nx_tmp_write(dir, "tick.timer",
                          "[Unit]\nRequires=web.socket\nAfter=web.socket\n"
                          "[Timer]\nOnActiveSec=1s\nUnit=web\n"));

    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 0);
    NX_CHECK_INT(nx_check_exit_code(&report, false), 0);

    (void)snprintf(path, sizeof(path), "%s/bundle.target", dir);
    nx_check_report_init(&report);
    nx_check_file(&report, path);
    NX_CHECK_INT(report.files, 1);
    NX_CHECK_INT(nx_check_count(&report, NX_CHECK_ERROR), 0);

    NX_CHECK(nx_tmp_write(dir, "missing.service",
                          "[Unit]\nRequires=absent.target\n"
                          "[Service]\nExecStart=/bin/true\n"));
    nx_check_report_init(&report);
    nx_check_dir(&report, dir);
    NX_CHECK(report_has(&report, NX_CHECK_ERROR,
                        "dependency target has no unit file in this directory"));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_valid_directory_is_clean);
    NX_RUN(nx_test_broken_directory_reports_every_class);
    NX_RUN(nx_test_single_file_and_unknown_type);
    NX_RUN(nx_test_missing_directory_and_exec_unverified);
    NX_RUN(nx_test_report_renderings);
    NX_RUN(nx_test_suppressed_errors_still_fail);
    NX_RUN(nx_test_semantic_rules);
    NX_RUN(nx_test_service_dependency_to_socket_is_linked);
    NX_RUN(nx_test_target_and_type_identity);
    NX_TEST_END();
}
