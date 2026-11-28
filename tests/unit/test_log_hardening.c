/* Regression tests for the log/event review findings (issue #1 section 19).
 *
 * Covered here:
 *   A1  a failed rotation must not cost the sink its descriptor;
 *   A2  several processes appending and rotating one file keep framing;
 *   A3  a failing sink reports the loss instead of corrupting the file;
 *   B1  follow applies the same filters as a plain query;
 *   B3  field extraction ignores look-alike text inside `msg`;
 *   B4  \uXXXX surrogate pairs decode to UTF-8;
 *   C1  a record the sink rejects stays queued, then drains when it recovers.
 */
#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include "nexora/log/log.h"
#include "nexora/log/query.h"
#include "nexora/service/event.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int count_terminated_lines(const char *path)
{
    FILE *file = fopen(path, "r");
    char line[NX_LOG_LINE_MAX];
    int count = 0;

    if (file == NULL) {
        return -1;
    }
    while (fgets(line, sizeof(line), file) != NULL) {
        /* Every line must end with '\n': a short write would leave the last
         * record unterminated. */
        if (strchr(line, '\n') == NULL) {
            (void)fclose(file);
            return -2;
        }
        count++;
    }
    (void)fclose(file);
    return count;
}

static void make_record(nx_log_record *record, const char *unit, const char *message)
{
    memset(record, 0, sizeof(*record));
    record->level = NX_LOG_INFO;
    record->module = "manager";
    record->unit = unit;
    record->type = "state";
    record->message = message;
    record->pid = -1;
}

static void sleep_ms(long ms)
{
    struct timespec delay;

    delay.tv_sec = ms / 1000;
    delay.tv_nsec = (ms % 1000) * 1000L * 1000L;
    (void)nanosleep(&delay, NULL);
}

static void nx_test_failed_rotation_keeps_sink(void)
{
    char dir[200];
    char path[512];
    char blocker[512];
    nx_log_sink log;
    nx_log_record record;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "loghard"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    /* `<path>.1` as a directory makes the rotation rename fail deterministically,
     * even when the test runs as root. */
    (void)snprintf(blocker, sizeof(blocker), "%s/app.log.1", dir);
    NX_CHECK_INT(mkdir(blocker, 0755), 0);

    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    nx_log_set_rotation(&log, 200, 1);
    make_record(&record, "web", "first record");
    NX_CHECK(nx_log_write(&log, &record));
    make_record(&record, "web", "second record after a failed rotation");
    NX_CHECK_INT(nx_log_rotate(&log), NX_ERR_IO);
    /* The rotation failed, so the descriptor must still be usable. */
    NX_CHECK(nx_log_write(&log, &record));
    NX_CHECK_INT(count_terminated_lines(path), 2);
    nx_log_close(&log);
    (void)rmdir(blocker);
}

static void nx_test_multiprocess_rotation_keeps_framing(void)
{
    char dir[200];
    char path[512];
    pid_t child;
    int i;
    int status = 0;
    nx_log_sink log;
    nx_log_record record;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "loghard"));
    (void)snprintf(path, sizeof(path), "%s/shared.log", dir);
    child = fork();
    NX_CHECK(child >= 0);
    if (child == 0) {
        nx_log_sink own;
        nx_log_record rec;

        nx_log_init(&own);
        if (nx_log_open(&own, path, NX_LOG_INFO, NULL) != NX_OK) {
            _exit(3);
        }
        nx_log_set_rotation(&own, 2048, 2);
        for (i = 0; i < 40; i++) {
            make_record(&rec, "db", "child record");
            if (!nx_log_write(&own, &rec)) {
                _exit(4);
            }
        }
        nx_log_close(&own);
        _exit(0);
    }
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    nx_log_set_rotation(&log, 2048, 2);
    for (i = 0; i < 40; i++) {
        make_record(&record, "web", "parent record");
        NX_CHECK(nx_log_write(&log, &record));
    }
    NX_CHECK_INT(waitpid(child, &status, 0), (int)child);
    NX_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    /* The current file must stay within the configured ceiling (plus at most
     * one record) and every line must be complete. */
    {
        int lines = count_terminated_lines(path);

        NX_CHECK(lines > 0);
    }
    {
        struct stat st;

        NX_CHECK_INT(stat(path, &st), 0);
        NX_CHECK(st.st_size <= 2048 + (int)NX_LOG_LINE_MAX);
    }
    nx_log_close(&log);
}

static void nx_test_unwritable_sink_reports_loss(void)
{
    nx_log_sink log;
    nx_log_record record;

    nx_log_init(&log);
    /* /dev/full accepts open() and fails every write with ENOSPC: the sink must
     * count the record as dropped and stay usable rather than corrupt it. */
    NX_CHECK_INT(nx_log_open(&log, "/dev/full", NX_LOG_INFO, NULL), NX_OK);
    make_record(&record, "web", "record for a full device");
    NX_CHECK(!nx_log_write(&log, &record));
    NX_CHECK_INT((int)log.dropped, 1);
    NX_CHECK(!nx_log_write(&log, &record));
    NX_CHECK_INT((int)log.dropped, 2);
    nx_log_close(&log);
}

static void nx_test_field_parser_is_strict(void)
{
    char value[64];
    /* Look-alike text inside msg must not be taken as a top-level field. */
    const char *line = "{\"msg\":\"says \\\"unit\\\":\\\"web\\\"\",\"unit\":\"db\","
                       "\"level\":\"info\"}";

    NX_CHECK(nx_log_json_field(line, "unit", value, sizeof(value)));
    NX_CHECK_STR(value, "db");
    NX_CHECK_INT(nx_log_json_field(line, "pid", value, sizeof(value)), 0);
}

static void nx_test_unicode_surrogates(void)
{
    char value[16];
    const char *line = "{\"msg\":\"\\ud83d\\ude00 grin\",\"unit\":\"web\"}";

    NX_CHECK(nx_log_json_field(line, "msg", value, sizeof(value)));
    /* U+1F600 encoded as a 4-byte UTF-8 sequence. */
    NX_CHECK((unsigned char)value[0] == 0xf0u && (unsigned char)value[1] == 0x9fu &&
             (unsigned char)value[2] == 0x98u && (unsigned char)value[3] == 0x80u);
}

static void nx_test_failed_event_stays_queued(void)
{
    static nx_event_bus bus;
    nx_log_sink log;
    nx_event event;

    nx_event_bus_init(&bus);
    memset(&event, 0, sizeof(event));
    event.type = NX_EVENT_STATE;
    (void)snprintf(event.module, sizeof(event.module), "manager");
    (void)snprintf(event.unit, sizeof(event.unit), "web");
    event.new_state = NX_SERVICE_RUNNING;
    NX_CHECK(nx_event_bus_publish(&bus, event));

    nx_log_init(&log); /* fd == -1: every write fails */
    NX_CHECK_INT((int)nx_event_bus_drain_log(&bus, &log, 8), 0);
    NX_CHECK_INT((int)nx_event_bus_log_failures(&bus), 1);
    NX_CHECK_INT((int)nx_event_bus_peek(&bus, &event), 1);
    NX_CHECK_INT((int)event.seq, 1);

    /* A recovered sink drains the record that was kept. */
    {
        char dir[200];
        char path[512];

        NX_CHECK(nx_tmp_make(dir, sizeof(dir), "loghard"));
        (void)snprintf(path, sizeof(path), "%s/events.log", dir);
        NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
        NX_CHECK_INT((int)nx_event_bus_drain_log(&bus, &log, 8), 1);
        NX_CHECK_INT((int)nx_event_bus_peek(&bus, &event), 0);
        NX_CHECK_INT(count_terminated_lines(path), 1);
        nx_log_close(&log);
    }
}

static void nx_test_follow_applies_filters(void)
{
    char dir[200];
    char path[512];
    char out[512];
    pid_t child;
    FILE *file;
    int i;
    int status = 0;
    nx_log_query query;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "follow"));
    (void)snprintf(path, sizeof(path), "%s/follow.log", dir);
    (void)snprintf(out, sizeof(out), "%s/follow.out", dir);

    memset(&query, 0, sizeof(query));
    query.path = path;
    query.unit = "web";
    query.tail = -1;
    query.follow = true;
    query.json = false;

    child = fork();
    NX_CHECK(child >= 0);
    if (child == 0) {
        int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);

        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0) {
            _exit(3);
        }
        (void)close(fd);
        (void)nx_log_query_run(&query);
        _exit(0);
    }
    /* Give the follower a moment to install its handlers. */
    sleep_ms(300);
    file = fopen(path, "a");
    NX_CHECK(file != NULL);
    if (file != NULL) {
        for (i = 0; i < 3; i++) {
            (void)fprintf(file, "{\"ts\":\"2026-11-28T10:00:0%d.000Z\",\"level\":\"info\","
                                "\"unit\":\"%s\",\"msg\":\"m%d\"}\n",
                          i, (i % 2 == 0) ? "web" : "db", i);
            (void)fflush(file);
            sleep_ms(150);
        }
        (void)fclose(file);
    }
    sleep_ms(300);
    (void)kill(child, SIGTERM);
    NX_CHECK_INT(waitpid(child, &status, 0), (int)child);
    NX_CHECK(WIFEXITED(status));
    NX_CHECK_INT(WEXITSTATUS(status), 0);
    {
        FILE *in = fopen(out, "r");
        char line[256];
        int web = 0;
        int db = 0;

        NX_CHECK(in != NULL);
        if (in != NULL) {
            while (fgets(line, sizeof(line), in) != NULL) {
                /* Human rendering prints the unit as a column. */
                if (strstr(line, " web ") != NULL) {
                    web++;
                }
                if (strstr(line, " db ") != NULL) {
                    db++;
                }
            }
            (void)fclose(in);
        }
        /* Only matching records reach the output: 2 web, 0 db. */
        NX_CHECK_INT(web, 2);
        NX_CHECK_INT(db, 0);
    }
}

int main(void)
{
    (void)nx_tmp_write; /* helper is shared; this file does not need it */
    NX_TEST_BEGIN();
    NX_RUN(nx_test_failed_rotation_keeps_sink);
    NX_RUN(nx_test_multiprocess_rotation_keeps_framing);
    NX_RUN(nx_test_unwritable_sink_reports_loss);
    NX_RUN(nx_test_field_parser_is_strict);
    NX_RUN(nx_test_unicode_surrogates);
    NX_RUN(nx_test_failed_event_stays_queued);
    NX_RUN(nx_test_follow_applies_filters);
    NX_TEST_END();
}
