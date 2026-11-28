#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include "nexora/log/log.h"

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int count_lines(const char *path)
{
    FILE *file = fopen(path, "r");
    char line[NX_LOG_LINE_MAX];
    int count = 0;

    if (file == NULL) {
        return -1;
    }
    while (fgets(line, sizeof(line), file) != NULL) {
        count++;
    }
    (void)fclose(file);
    return count;
}

static int file_size(const char *path)
{
    struct stat st;

    if (stat(path, &st) != 0) {
        return -1;
    }
    return (int)st.st_size;
}

static void write_records(nx_log_sink *log, int count, const char *prefix)
{
    nx_log_record record;

    for (int i = 0; i < count; i++) {
        memset(&record, 0, sizeof(record));
        record.level = NX_LOG_INFO;
        record.module = "manager";
        record.message = prefix;
        (void)nx_log_write(log, &record);
    }
}

static void nx_test_rotation_and_retention(void)
{
    char dir[256];
    char path[512];
    char rotated[520];
    nx_log_sink log;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logrotate"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    nx_log_set_rotation(&log, 240, 2);
    write_records(&log, 40, "rotation payload");

    NX_CHECK(log.rotations >= 2);
    NX_CHECK_INT(log.dropped, 0);
    NX_CHECK(count_lines(path) > 0);

    (void)snprintf(rotated, sizeof(rotated), "%s.1", path);
    NX_CHECK(count_lines(rotated) > 0);
    (void)snprintf(rotated, sizeof(rotated), "%s.2", path);
    NX_CHECK(count_lines(rotated) > 0);
    (void)snprintf(rotated, sizeof(rotated), "%s.3", path);
    NX_CHECK_INT(count_lines(rotated), -1);
    NX_CHECK(file_size(path) <= 240);
    nx_log_close(&log);
}

static void nx_test_keep_zero_truncates_in_place(void)
{
    char dir[256];
    char path[512];
    nx_log_sink log;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logtrunc"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    nx_log_set_rotation(&log, 200, 0);
    write_records(&log, 30, "truncate payload");

    NX_CHECK(log.rotations >= 1);
    NX_CHECK(file_size(path) <= 200);
    nx_log_close(&log);
}

static void nx_test_boundary_does_not_rotate_on_first_line(void)
{
    char dir[256];
    char path[512];
    nx_log_sink log;
    nx_log_record record;
    char one[NX_LOG_LINE_MAX];
    size_t len;

    memset(&record, 0, sizeof(record));
    record.level = NX_LOG_INFO;
    record.message = "exact";
    len = nx_log_format_line(&record, one, sizeof(one));

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logbound"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    nx_log_set_rotation(&log, len, 1);
    /* An empty file must never rotate before its first record. */
    NX_CHECK(nx_log_write(&log, &record));
    NX_CHECK_INT(log.rotations, 0);
    NX_CHECK(nx_log_write(&log, &record));
    NX_CHECK_INT(log.rotations, 1);
    NX_CHECK(file_size(path) <= (int)len);
    nx_log_close(&log);
}

static void nx_test_rotate_rejects_non_file_sink(void)
{
    nx_log_sink log;

    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, "-", NX_LOG_INFO, NULL), NX_OK);
    NX_CHECK_INT(nx_log_rotate(&log), NX_ERR_UNSUPPORTED);
    nx_log_close(&log);
    NX_CHECK_INT(nx_log_rotate(&log), NX_ERR_UNSUPPORTED);
}

static void nx_test_open_reports_permission_error(void)
{
    char dir[256];
    char path[512];
    nx_log_sink log;

    if (geteuid() == 0) {
        NX_SKIP("permission-denied open requires a non-root user");
        return;
    }
    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logperm"));
    (void)snprintf(path, sizeof(path), "%s/readonly.log", dir);
    NX_CHECK_INT(chmod(dir, 0500), 0);
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_ERR_PERMISSION);
    NX_CHECK_INT(chmod(dir, 0700), 0);
}

static void nx_test_open_reports_path_errors(void)
{
    char too_long[NX_LOG_PATH_MAX + 64];
    nx_log_sink log;

    memset(too_long, 'a', sizeof(too_long));
    too_long[sizeof(too_long) - 1] = '\0';
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, too_long, NX_LOG_INFO, NULL), NX_ERR_INVALID_ARGUMENT);
}

static void nx_test_open_adopts_existing_size(void)
{
    char dir[256];
    char path[512];
    nx_log_sink log;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logappend"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    NX_CHECK(nx_tmp_write(dir, "app.log", "existing line\n"));
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    NX_CHECK(log.bytes_written >= (uint64_t)strlen("existing line\n"));
    nx_log_close(&log);
}

static void nx_test_restart_rotates_an_oversized_file(void)
{
    char dir[256];
    char path[512];
    nx_log_sink log;
    nx_log_record record;
    size_t i;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logrestart"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    nx_log_set_rotation(&log, 30, 1);
    memset(&record, 0, sizeof(record));
    record.level = NX_LOG_INFO;
    record.message = "restart payload";
    for (i = 0; i < 5; i++) {
        (void)nx_log_write(&log, &record);
    }
    nx_log_close(&log);

    /* Reopen with a much smaller budget: the existing file already exceeds it. */
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    nx_log_set_rotation(&log, 60, 1);
    (void)nx_log_write(&log, &record);
    NX_CHECK_INT(log.rotations, 1);
    nx_log_close(&log);
}

static void nx_test_concurrent_writers_do_not_corrupt_framing(void)
{
    char dir[256];
    char path[512];
    pid_t children[4];
    int i;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logconc"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    for (i = 0; i < 4; i++) {
        children[i] = fork();
        NX_CHECK(children[i] >= 0);
        if (children[i] == 0) {
            nx_log_sink log;
            nx_log_record record;
            nx_log_init(&log);
            if (nx_log_open(&log, path, NX_LOG_INFO, NULL) != NX_OK) {
                _exit(2);
            }
            nx_log_set_rotation(&log, 0, 0);
            memset(&record, 0, sizeof(record));
            record.level = NX_LOG_INFO;
            record.unit = "web";
            record.message = "concurrent";
            for (int n = 0; n < 10; n++) {
                (void)nx_log_write(&log, &record);
            }
            nx_log_close(&log);
            _exit(0);
        }
    }
    for (i = 0; i < 4; i++) {
        int status = 0;
        NX_CHECK_INT(waitpid(children[i], &status, 0), children[i]);
        NX_CHECK_INT(status, 0);
    }
    /* Every record is one physical line: 4 writers x 10 records. */
    NX_CHECK_INT(count_lines(path), 40);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_rotation_and_retention);
    NX_RUN(nx_test_keep_zero_truncates_in_place);
    NX_RUN(nx_test_boundary_does_not_rotate_on_first_line);
    NX_RUN(nx_test_rotate_rejects_non_file_sink);
    NX_RUN(nx_test_open_reports_permission_error);
    NX_RUN(nx_test_open_reports_path_errors);
    NX_RUN(nx_test_open_adopts_existing_size);
    NX_RUN(nx_test_restart_rotates_an_oversized_file);
    NX_RUN(nx_test_concurrent_writers_do_not_corrupt_framing);
    NX_TEST_END();
}
