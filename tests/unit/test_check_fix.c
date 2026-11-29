#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/check/fix.h"
#include "nexora/config/unit.h"

static int read_text(const char *path, char *out, size_t cap)
{
    FILE *fp = fopen(path, "r");
    size_t n;

    if (fp == NULL) {
        return 0;
    }
    n = fread(out, 1, cap - 1u, fp);
    fclose(fp);
    out[n] = '\0';
    return 1;
}

static void test_fixes_structure_and_typos(void)
{
    char dir[256];
    char path[512];
    char text[1024];
    nx_fix_summary summary = {0};
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "fix"));
    NX_CHECK(nx_tmp_write(dir, "web.service",
                          "\xEF\xBB\xBF[unit]\r\n"
                          "description: demo\r\n"
                          "requires: db\r\n"
                          "[servce]\r\n"
                          "execstrat: /bin/true\r\n"
                          "type: simple\r\n"
                          "environment: FOO=bar\r\n"
                          "# keep  \r\n"));
    (void)snprintf(path, sizeof(path), "%s/web.service", dir);
    NX_CHECK_INT(nx_check_fix_path(path, &summary, NULL), NX_OK);
    NX_CHECK(summary.changes >= 5u);
    NX_CHECK_INT(summary.changed_files, 1);
    NX_CHECK_INT(summary.errors, 0);
    NX_CHECK(read_text(path, text, sizeof(text)));
    NX_CHECK(strstr(text, "[Unit]\nDescription=demo\nRequires=db\n[Service]\n") == text);
    NX_CHECK(strstr(text, "ExecStart=/bin/true\nType=simple\nEnvironment=FOO=bar\n") != NULL);
    NX_CHECK(strstr(text, "# keep  \n") != NULL);
    NX_CHECK(strstr(text, "\r") == NULL);

    memset(&unit, 0, sizeof(unit));
    memset(&diag, 0, sizeof(diag));
    NX_CHECK_INT(nx_unit_parse_file(path, &unit, &diag), NX_OK);
    NX_CHECK_STR(unit.name, "web");
    NX_CHECK_STR(unit.description, "demo");
    NX_CHECK_INT(unit.environment_count, 1);
    NX_CHECK_STR(unit.environment[0], "FOO=bar");
}

static void test_unknown_key_is_left_alone(void)
{
    char dir[256];
    char path[512];
    char before[512];
    char after[512];
    nx_fix_summary summary = {0};
    nx_unit unit;
    nx_unit_diag diag;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "fixunknown"));
    NX_CHECK(nx_tmp_write(dir, "bad.service",
                          "[Service]\nExecStart=/bin/true\nBogus=1\n"));
    (void)snprintf(path, sizeof(path), "%s/bad.service", dir);
    NX_CHECK(read_text(path, before, sizeof(before)));
    NX_CHECK_INT(nx_check_fix_path(path, &summary, NULL), NX_OK);
    NX_CHECK_INT(summary.changes, 0);
    NX_CHECK_INT(summary.changed_files, 0);
    NX_CHECK(read_text(path, after, sizeof(after)));
    NX_CHECK_STR(after, before);
    memset(&unit, 0, sizeof(unit));
    memset(&diag, 0, sizeof(diag));
    NX_CHECK_INT(nx_unit_parse_file(path, &unit, &diag), NX_ERR_PARSE);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "Bogus") != NULL);
}

static void test_directory_and_non_unit_skip(void)
{
    char dir[256];
    nx_fix_summary summary = {0};

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "fixdir"));
    NX_CHECK(nx_tmp_write(dir, "README", "not a unit\n"));
    NX_CHECK(nx_tmp_write(dir, "one.service", "[service]\nexecstart=/bin/true\n"));
    NX_CHECK_INT(nx_check_fix_path(dir, &summary, NULL), NX_OK);
    NX_CHECK_INT(summary.files, 1);
    NX_CHECK_INT(summary.changed_files, 1);
    NX_CHECK_INT(summary.skipped, 0);

    memset(&summary, 0, sizeof(summary));
    NX_CHECK_INT(nx_check_fix_path("/tmp/not-a-unit-file", &summary, NULL), NX_ERR_NOT_FOUND);
    NX_CHECK_INT(summary.errors, 1);

    memset(&summary, 0, sizeof(summary));
    {
        char readme[512];
        (void)snprintf(readme, sizeof(readme), "%s/README", dir);
        NX_CHECK_INT(nx_check_fix_path(readme, &summary, NULL), NX_OK);
        NX_CHECK_INT(summary.files, 0);
        NX_CHECK_INT(summary.skipped, 1);
        NX_CHECK_INT(summary.errors, 0);
    }
}

static size_t open_fd_count(void)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *ent;
    size_t n = 0;

    if (d == NULL) {
        return 0;
    }
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") != 0 && strcmp(ent->d_name, "..") != 0) {
            n++;
        }
    }
    (void)closedir(d);
    return n;
}

static int deny_fsync(int fd)
{
    (void)fd;
    errno = EIO;
    return -1;
}

/* A failed fsync must still close the temporary-file descriptor. The old
 * short-circuit expression skipped close(), leaking one FD per failed repair. */
static void test_fsync_failure_closes_temporary_fd(void)
{
    char dir[256];
    char path[512];
    char before[512];
    char after[512];
    nx_fix_summary summary = {0};
    size_t fds_before;
    size_t fds_after;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "fixfsync"));
    NX_CHECK(nx_tmp_write(dir, "web.service", "[service]\nexecstart=/bin/true\n"));
    (void)snprintf(path, sizeof(path), "%s/web.service", dir);
    NX_CHECK(read_text(path, before, sizeof(before)));
    fds_before = open_fd_count();
    nx_fix_set_fsync_hook(deny_fsync);
    NX_CHECK_INT(nx_check_fix_path(path, &summary, NULL), NX_ERR_IO);
    nx_fix_set_fsync_hook(NULL);
    NX_CHECK_INT(summary.errors, 1);
    NX_CHECK_INT(summary.changed_files, 0);
    NX_CHECK(read_text(path, after, sizeof(after)));
    NX_CHECK_STR(after, before);
    fds_after = open_fd_count();
    NX_CHECK_INT(fds_after, fds_before);
}

static void test_unchanged_file_is_not_rewritten(void)
{
    char dir[256];
    char fixed_path[512];
    char stable_path[512];
    struct stat before;
    struct stat after;
    nx_fix_summary summary = {0};

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "fixinode"));
    NX_CHECK(nx_tmp_write(dir, "a.service", "[service]\nexecstart=/bin/true\n"));
    NX_CHECK(nx_tmp_write(dir, "b.service", "[Service]\nExecStart=/bin/true\n"));
    (void)snprintf(fixed_path, sizeof(fixed_path), "%s/a.service", dir);
    (void)snprintf(stable_path, sizeof(stable_path), "%s/b.service", dir);
    NX_CHECK_INT(stat(stable_path, &before), 0);
    NX_CHECK_INT(nx_check_fix_path(dir, &summary, NULL), NX_OK);
    NX_CHECK_INT(stat(stable_path, &after), 0);
    NX_CHECK_INT(before.st_ino, after.st_ino);
    NX_CHECK_INT(summary.changed_files, 1);
    NX_CHECK(access(fixed_path, F_OK) == 0);
}

static void test_bare_cr_and_nul_are_not_rewritten(void)
{
    char dir[256];
    char path[512];
    char before[512];
    char after[512];
    struct stat st;
    nx_fix_summary summary = {0};
    int fd;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "fixbytes"));
    NX_CHECK(nx_tmp_write(dir, "cr.service", "[Service]\rExecStart=/bin/true\n"));
    (void)snprintf(path, sizeof(path), "%s/cr.service", dir);
    NX_CHECK(read_text(path, before, sizeof(before)));
    NX_CHECK_INT(nx_check_fix_path(path, &summary, NULL), NX_OK);
    NX_CHECK_INT(summary.changes, 0);
    NX_CHECK(read_text(path, after, sizeof(after)));
    NX_CHECK_STR(after, before);

    memset(&summary, 0, sizeof(summary));
    NX_CHECK(nx_tmp_write(dir, "nul.service", "[Service]\nExecStart=/bin/true\n"));
    (void)snprintf(path, sizeof(path), "%s/nul.service", dir);
    fd = open(path, O_WRONLY | O_APPEND);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(write(fd, "\0Bogus=1\n", 9) == 9);
        (void)close(fd);
    }
    NX_CHECK_INT(stat(path, &st), 0);
    {
        off_t size = st.st_size;
        NX_CHECK_INT(nx_check_fix_path(path, &summary, NULL), NX_ERR_PARSE);
        NX_CHECK_INT(summary.changed_files, 0);
        NX_CHECK_INT(stat(path, &st), 0);
        NX_CHECK_INT(st.st_size, size);
    }
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_fixes_structure_and_typos);
    NX_RUN(test_unknown_key_is_left_alone);
    NX_RUN(test_directory_and_non_unit_skip);
    NX_RUN(test_fsync_failure_closes_temporary_fd);
    NX_RUN(test_unchanged_file_is_not_rewritten);
    NX_RUN(test_bare_cr_and_nul_are_not_rewritten);
    NX_TEST_END();
}
