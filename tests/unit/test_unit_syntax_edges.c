#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "nexora/activation/socket.h"
#include "nexora/check/check.h"
#include "nexora/config/unit.h"
#include "nexora/timer/timer.h"

static int write_raw(const char *suffix, const unsigned char *data, size_t len, char *path,
                     size_t cap)
{
    char dir[256];
    int fd;

    if (!nx_tmp_make(dir, sizeof(dir), "syntax-edge")) {
        return 0;
    }
    (void)snprintf(path, cap, "%s/%s", dir, suffix);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return 0;
    }
    if (write(fd, data, len) != (ssize_t)len) {
        (void)close(fd);
        return 0;
    }
    (void)close(fd);
    return 1;
}

static nx_error parse_service(const unsigned char *data, size_t len, nx_unit_diag *diag)
{
    char path[512];
    nx_unit unit;

    if (!write_raw("case.service", data, len, path, sizeof(path))) {
        return NX_ERR_IO;
    }
    return nx_unit_parse_file(path, &unit, diag);
}

static nx_error parse_socket(const unsigned char *data, size_t len, nx_unit_diag *diag)
{
    char path[512];
    nx_socket_unit unit;

    if (!write_raw("case.socket", data, len, path, sizeof(path))) {
        return NX_ERR_IO;
    }
    return nx_socket_unit_parse_file(path, &unit, diag);
}

static nx_error parse_timer(const unsigned char *data, size_t len, nx_unit_diag *diag)
{
    char path[512];
    nx_timer_unit unit;

    if (!write_raw("case.timer", data, len, path, sizeof(path))) {
        return NX_ERR_IO;
    }
    return nx_timer_unit_parse_file(path, &unit, diag);
}

static void nx_test_valid_file_path(void)
{
    char dir[256];
    char path[512];
    nx_unit unit;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "syntax-valid"));
    NX_CHECK(nx_tmp_write(dir, "case.service", "[Service]\nExecStart=/bin/true\n"));
    (void)snprintf(path, sizeof(path), "%s/case.service", dir);
    NX_CHECK_INT(nx_unit_parse_file(path, &unit, NULL), NX_OK);
}

static void nx_test_error_propagation_without_diag(void)
{
    static const unsigned char bad_service[] =
        "[Service]\nExecStart=/bin/true\nBogus=1\n";
    static const unsigned char bad_socket[] =
        "[Socket]\nListenStream=/tmp/x.sock\nService=web\nBogus=1\n";
    static const unsigned char bad_timer[] =
        "[Timer]\nOnActiveSec=5s\nUnit=web.service\nBogus=1\n";

    NX_CHECK_INT(parse_service(bad_service, sizeof(bad_service) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_socket(bad_socket, sizeof(bad_socket) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_timer(bad_timer, sizeof(bad_timer) - 1, NULL), NX_ERR_PARSE);
}

static void nx_test_embedded_nul_is_rejected(void)
{
    static const unsigned char service_nul[] =
        "[Service]\nExecStart=/bin/true\n\0Bogus=1\n";
    static const unsigned char socket_nul[] =
        "[Socket]\nListenStream=/tmp/x.sock\nService=web\n\0Bogus=1\n";
    static const unsigned char timer_nul[] =
        "[Timer]\nOnActiveSec=5s\nUnit=web.service\n\0Bogus=1\n";

    NX_CHECK_INT(parse_service(service_nul, sizeof(service_nul) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_socket(socket_nul, sizeof(socket_nul) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_timer(timer_nul, sizeof(timer_nul) - 1, NULL), NX_ERR_PARSE);
}

static void nx_test_line_endings(void)
{
    static const unsigned char crlf[] = "[Service]\r\nExecStart=/bin/true\r\n";
    static const unsigned char bare_cr[] = "[Service]\rExecStart=/bin/true\n";
    static const unsigned char inline_cr[] = "[Service]\nExecStart=/bin/true\rBogus=1\n";
    static const unsigned char trailing_cr[] = "[Service]\nExecStart=/bin/true\r";

    NX_CHECK_INT(parse_service(crlf, sizeof(crlf) - 1, NULL), NX_OK);
    NX_CHECK_INT(parse_service(bare_cr, sizeof(bare_cr) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_service(inline_cr, sizeof(inline_cr) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_service(trailing_cr, sizeof(trailing_cr) - 1, NULL), NX_ERR_PARSE);
}

static void nx_test_utf8_validation(void)
{
    static const unsigned char good[] =
        "[Unit]\nDescription=service \xe6\x9c\x8d\xe6\x9c\x8d\xe5\x8a\xa1\n"
        "[Service]\nExecStart=/bin/true\n";
    static const unsigned char bad_cont[] =
        "[Unit]\nDescription=\xc3\x28\n[Service]\nExecStart=/bin/true\n";
    static const unsigned char truncated[] =
        "[Unit]\nDescription=\xe2\x82\n[Service]\nExecStart=/bin/true\n";
    static const unsigned char overlong[] =
        "[Unit]\nDescription=\xc0\xaf\n[Service]\nExecStart=/bin/true\n";
    static const unsigned char surrogate[] =
        "[Unit]\nDescription=\xed\xa0\x80\n[Service]\nExecStart=/bin/true\n";
    static const unsigned char too_high[] =
        "[Unit]\nDescription=\xf4\x90\x80\x80\n[Service]\nExecStart=/bin/true\n";
    static const unsigned char socket_bad[] =
        "[Socket]\nListenStream=/tmp/\xc3\x28.sock\nService=web\n";
    static const unsigned char timer_bad[] =
        "[Timer]\nOnActiveSec=5s\nDescription=\xc3\x28\n";

    NX_CHECK_INT(parse_service(good, sizeof(good) - 1, NULL), NX_OK);
    NX_CHECK_INT(parse_service(bad_cont, sizeof(bad_cont) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_service(truncated, sizeof(truncated) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_service(overlong, sizeof(overlong) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_service(surrogate, sizeof(surrogate) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_service(too_high, sizeof(too_high) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_socket(socket_bad, sizeof(socket_bad) - 1, NULL), NX_ERR_PARSE);
    NX_CHECK_INT(parse_timer(timer_bad, sizeof(timer_bad) - 1, NULL), NX_ERR_PARSE);
}

static void nx_test_checker_rejects_same_input(void)
{
    char dir[256];
    char path[512];
    nx_check_report report;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "syntax-check"));
    NX_CHECK(nx_tmp_write(dir, "case.service", "[Service]\rExecStart=/bin/true\n"));
    (void)snprintf(path, sizeof(path), "%s/case.service", dir);
    nx_check_report_init(&report);
    nx_check_file(&report, path);
    NX_CHECK(nx_check_count(&report, NX_CHECK_ERROR) >= 1u);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_valid_file_path);
    NX_RUN(nx_test_error_propagation_without_diag);
    NX_RUN(nx_test_embedded_nul_is_rejected);
    NX_RUN(nx_test_line_endings);
    NX_RUN(nx_test_utf8_validation);
    NX_RUN(nx_test_checker_rejects_same_input);
    NX_TEST_END();
}
