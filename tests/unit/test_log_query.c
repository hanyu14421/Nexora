#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include "nexora/log/log.h"
#include "nexora/log/query.h"

#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

static void write_fixture(const char *path)
{
    nx_log_sink log;
    nx_log_record record;

    nx_log_init(&log);
    if (nx_log_open(&log, path, NX_LOG_DEBUG, NULL) != NX_OK) {
        return;
    }
    nx_log_set_rotation(&log, 0, 0);

    memset(&record, 0, sizeof(record));
    record.timestamp = "2026-11-28T09:00:00.000Z";
    record.level = NX_LOG_INFO;
    record.unit = "web";
    record.module = "manager";
    record.type = "state";
    record.message = "started";
    (void)nx_log_write(&log, &record);

    memset(&record, 0, sizeof(record));
    record.timestamp = "2026-11-28T10:00:00.000Z";
    record.level = NX_LOG_WARN;
    record.unit = "db";
    record.module = "manager";
    record.type = "state";
    record.message = "failed";
    (void)nx_log_write(&log, &record);

    memset(&record, 0, sizeof(record));
    record.timestamp = "2026-11-28T11:00:00.000Z";
    record.level = NX_LOG_ERROR;
    record.unit = "web";
    record.module = "socket";
    record.type = "activation";
    record.message = "trigger";
    (void)nx_log_write(&log, &record);

    nx_log_close(&log);
}

static void nx_test_filter_matching(void)
{
    char dir[256];
    char path[512];
    nx_log_query query;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logquery"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    NX_CHECK(nx_tmp_write(dir, "marker", "marker\n"));
    write_fixture(path);

    memset(&query, 0, sizeof(query));
    query.path = path;
    query.tail = -1;
    NX_CHECK(nx_log_line_matches(&query, "{\"ts\":\"2026-11-28T09:00:00.000Z\",\"level\":\"info\","
                                            "\"unit\":\"web\",\"module\":\"manager\"}\n"));

    query.unit = "db";
    NX_CHECK(!nx_log_line_matches(&query, "{\"unit\":\"web\",\"level\":\"info\"}\n"));
    NX_CHECK(nx_log_line_matches(&query, "{\"unit\":\"db\",\"level\":\"info\"}\n"));

    query.unit = NULL;
    query.module = "socket";
    NX_CHECK(!nx_log_line_matches(&query, "{\"module\":\"manager\"}\n"));
    NX_CHECK(nx_log_line_matches(&query, "{\"module\":\"socket\"}\n"));

    query.module = NULL;
    query.has_min_level = true;
    query.min_level = NX_LOG_WARN;
    NX_CHECK(!nx_log_line_matches(&query, "{\"level\":\"info\"}\n"));
    NX_CHECK(nx_log_line_matches(&query, "{\"level\":\"warn\"}\n"));
    NX_CHECK(nx_log_line_matches(&query, "{\"level\":\"error\"}\n"));

    query.has_min_level = false;
    query.until = "2026-11-28T10:00:00.000Z";
    NX_CHECK(!nx_log_line_matches(&query, "{\"ts\":\"2026-11-28T11:00:00.000Z\"}\n"));
    NX_CHECK(nx_log_line_matches(&query, "{\"ts\":\"2026-11-28T09:00:00.000Z\"}\n"));
    query.until = NULL;
    query.since = "2026-11-28T10:00:00.000Z";
    NX_CHECK(!nx_log_line_matches(&query, "{\"ts\":\"2026-11-28T09:00:00.000Z\"}\n"));
    NX_CHECK(nx_log_line_matches(&query, "{\"ts\":\"2026-11-28T11:00:00.000Z\"}\n"));
}

static int redirect_stdout(const char *to)
{
    int fd = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);

    if (fd < 0) {
        return -1;
    }
    (void)fflush(stdout);
    if (dup2(fd, STDOUT_FILENO) < 0) {
        (void)close(fd);
        return -1;
    }
    (void)close(fd);
    return 0;
}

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

static void nx_test_run_filters_and_tail(void)
{
    char dir[256];
    char path[512];
    char out[512];
    nx_log_query query;
    int saved;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logrun"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    (void)snprintf(out, sizeof(out), "%s/out.jsonl", dir);
    write_fixture(path);

    memset(&query, 0, sizeof(query));
    query.path = path;
    query.json = true;
    query.tail = -1;
    saved = dup(STDOUT_FILENO);
    NX_CHECK(redirect_stdout(out) == 0);
    NX_CHECK_INT(nx_log_query_run(&query), 0);
    (void)fflush(stdout);
    (void)dup2(saved, STDOUT_FILENO);
    (void)close(saved);
    NX_CHECK_INT(count_lines(out), 3);

    /* Last N matching records. */
    query.unit = "web";
    query.tail = 1;
    query.json = false;
    saved = dup(STDOUT_FILENO);
    NX_CHECK(redirect_stdout(out) == 0);
    NX_CHECK_INT(nx_log_query_run(&query), 0);
    (void)fflush(stdout);
    (void)dup2(saved, STDOUT_FILENO);
    (void)close(saved);
    NX_CHECK_INT(count_lines(out), 1);
}

static void nx_test_missing_file_reports_error(void)
{
    nx_log_query query;

    memset(&query, 0, sizeof(query));
    query.path = "/tmp/definitely-not-a-nexora-log.txt";
    query.tail = -1;
    NX_CHECK_INT(nx_log_query_run(&query), 1);
    query.path = NULL;
    NX_CHECK_INT(nx_log_query_run(&query), 1);
}

static void nx_test_follow_reads_appends(void)
{
    char dir[256];
    char path[512];
    char out[512];
    nx_log_query query;
    nx_log_sink log;
    nx_log_record record;
    pid_t child;
    int status = 0;
    int lines = 0;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logfollow"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    (void)snprintf(out, sizeof(out), "%s/follow.out", dir);
    write_fixture(path);

    child = fork();
    NX_CHECK(child >= 0);
    if (child == 0) {
        int null_fd;
        if (redirect_stdout(out) != 0) {
            _exit(2);
        }
        null_fd = open("/dev/null", O_WRONLY);
        if (null_fd >= 0) {
            (void)dup2(null_fd, STDERR_FILENO);
            (void)close(null_fd);
        }
        memset(&query, 0, sizeof(query));
        query.path = path;
        query.json = true;
        query.tail = -1;
        query.follow = true;
        _exit(nx_log_query_run(&query));
    }
    /* Give the follower a moment to open the file, then append live records. */
    for (int attempt = 0; attempt < 20; attempt++) {
        {
            struct timespec delay = {0, 100 * 1000 * 1000L};
            (void)nanosleep(&delay, NULL);
        }
        nx_log_init(&log);
        if (nx_log_open(&log, path, NX_LOG_INFO, NULL) != NX_OK) {
            continue;
        }
        nx_log_set_rotation(&log, 0, 0);
        memset(&record, 0, sizeof(record));
        record.level = NX_LOG_INFO;
        record.unit = "live";
        record.message = "followed";
        (void)nx_log_write(&log, &record);
        nx_log_close(&log);
        lines = count_lines(out);
        if (lines >= 4) {
            break;
        }
    }
    (void)kill(child, SIGTERM);
    (void)waitpid(child, &status, 0);
    NX_CHECK_INT(status, 0);
    NX_CHECK(count_lines(out) >= 4);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_filter_matching);
    NX_RUN(nx_test_run_filters_and_tail);
    NX_RUN(nx_test_missing_file_reports_error);
    NX_RUN(nx_test_follow_reads_appends);
    NX_TEST_END();
}
