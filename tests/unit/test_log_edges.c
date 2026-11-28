/* Edge cases for the log read side and the event ring (issue #1 section 19,
 * B5 malformed/duplicated/oversized input, C3 queue full plus a consumer that
 * only drains a slice per pass). */
#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include "nexora/log/log.h"
#include "nexora/log/query.h"
#include "nexora/service/event.h"

#include <stdio.h>
#include <string.h>

static int count_terminated_lines(const char *path)
{
    FILE *file = fopen(path, "r");
    char line[NX_LOG_LINE_MAX];
    int count = 0;

    if (file == NULL) {
        return -1;
    }
    while (fgets(line, sizeof(line), file) != NULL) {
        if (strchr(line, '\n') == NULL) {
            (void)fclose(file);
            return -2;
        }
        count++;
    }
    (void)fclose(file);
    return count;
}

/* B5: malformed, duplicated and oversized input must never look like a match. */
static void nx_test_field_parser_edge_cases(void)
{
    char value[64];
    char small[4];
    static char line[8192];
    size_t at;
    size_t i;

    /* Truncated record: fields before the cut are still readable, the
     * unterminated one is simply not a match. */
    NX_CHECK(nx_log_json_field("{\"unit\":\"web\",\"msg\":\"cut", "unit", value,
                               sizeof(value)));
    NX_CHECK_STR(value, "web");
    NX_CHECK(!nx_log_json_field("{\"unit\":\"web\",\"msg\":\"cut", "msg", value,
                                sizeof(value)));

    /* Duplicate key: the first occurrence wins and the scan stops there. */
    NX_CHECK(nx_log_json_field("{\"unit\":\"first\",\"unit\":\"second\"}", "unit", value,
                               sizeof(value)));
    NX_CHECK_STR(value, "first");

    /* A non-string value is not an empty string: it does not match. */
    NX_CHECK(!nx_log_json_field("{\"unit\":42}", "unit", value, sizeof(value)));
    NX_CHECK(!nx_log_json_field("{\"unit\":{\"a\":1}}", "unit", value, sizeof(value)));

    /* A destination smaller than the value is reported as no match instead of
     * silently truncating into a string that would compare unequal anyway. */
    NX_CHECK(!nx_log_json_field("{\"unit\":\"abcdef\"}", "unit", small, sizeof(small)));
    small[0] = '\0';

    /* A very long record stays within the parser's bounds. */
    at = (size_t)snprintf(line, sizeof(line), "{\"unit\":\"web\",\"msg\":\"");
    for (i = 0; i < 6000u && at + 1u < sizeof(line); i++) {
        line[at++] = 'x';
    }
    line[at++] = '\"';
    line[at++] = '}';
    line[at] = '\0';
    NX_CHECK(nx_log_json_field(line, "unit", value, sizeof(value)));
    NX_CHECK_STR(value, "web");
}

/* C3: a full queue drops the oldest record, and a delayed consumer still gets
 * the backlog in order and only up to its per-pass limit. */
static void nx_test_queue_overflow_and_delayed_consumer(void)
{
    static nx_event_bus bus;
    nx_event event;
    nx_log_sink log;
    char dir[200];
    char path[512];
    int i;
    int extra = 5;

    nx_event_bus_init(&bus);
    for (i = 0; i < NX_EVENT_QUEUE_MAX + extra; i++) {
        memset(&event, 0, sizeof(event));
        event.type = NX_EVENT_OPERATION;
        (void)snprintf(event.unit, sizeof(event.unit), "web");
        (void)snprintf(event.message, sizeof(event.message), "op %d", i);
        NX_CHECK(nx_event_bus_publish(&bus, event));
    }
    /* The ring kept the newest NX_EVENT_QUEUE_MAX records and counted the loss. */
    NX_CHECK_INT((int)nx_event_bus_dropped(&bus), extra);
    NX_CHECK_INT((int)nx_event_bus_oldest(&bus), extra + 1);
    NX_CHECK_INT((int)nx_event_bus_latest(&bus), NX_EVENT_QUEUE_MAX + extra);

    /* A consumer that only drains a slice per pass must respect the limit. */
    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "loghard"));
    (void)snprintf(path, sizeof(path), "%s/backlog.log", dir);
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    NX_CHECK_INT((int)nx_event_bus_drain_log(&bus, &log, 12), 12);
    NX_CHECK_INT((int)nx_event_bus_oldest(&bus), extra + 13);
    NX_CHECK_INT(count_terminated_lines(path), 12);
    /* The rest is still queued, not lost. */
    NX_CHECK_INT((int)nx_event_bus_latest(&bus), NX_EVENT_QUEUE_MAX + extra);
    NX_CHECK(nx_event_bus_peek(&bus, &event));
    NX_CHECK_INT((int)event.seq, extra + 13);
    nx_log_close(&log);
}

int main(void)
{
    (void)nx_tmp_write; /* helper is shared; this file does not need it */
    NX_TEST_BEGIN();
    NX_RUN(nx_test_field_parser_edge_cases);
    NX_RUN(nx_test_queue_overflow_and_delayed_consumer);
    NX_TEST_END();
}
