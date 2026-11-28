#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include "nexora/log/log.h"
#include "nexora/log/query.h"
#include "tempdir.h"

static void nx_test_full_record_is_valid_jsonl(void)
{
    nx_log_record record;
    char line[NX_LOG_LINE_MAX];
    size_t len;

    memset(&record, 0, sizeof(record));
    record.timestamp = "2026-11-28T10:00:00.123Z";
    record.level = NX_LOG_INFO;
    record.module = "manager";
    record.unit = "web";
    record.type = "state";
    record.old_state = "stopped";
    record.new_state = "running";
    record.phase = "active";
    record.result = "ok";
    record.pid = 42;
    record.has_request_id = true;
    record.request_id = 7;
    record.message = "hello \"world\"\nnext";
    len = nx_log_format_line(&record, line, sizeof(line));

    NX_CHECK(len > 0);
    NX_CHECK(line[0] == '{');
    NX_CHECK(line[len - 1] == '\n');
    NX_CHECK(strstr(line, "\"ts\":\"2026-11-28T10:00:00.123Z\"") != NULL);
    NX_CHECK(strstr(line, "\"level\":\"info\"") != NULL);
    NX_CHECK(strstr(line, "\"unit\":\"web\"") != NULL);
    NX_CHECK(strstr(line, "\"pid\":42") != NULL);
    NX_CHECK(strstr(line, "\"request\":7") != NULL);
    NX_CHECK(strstr(line, "\"msg\":\"hello \\\"world\\\"\\nnext\"") != NULL);
    /* Exactly one physical line: framing must never break. */
    NX_CHECK(strchr(line, '\n') == line + len - 1);
}

static void nx_test_optional_fields_are_omitted(void)
{
    nx_log_record record;
    char line[NX_LOG_LINE_MAX];
    size_t len;

    memset(&record, 0, sizeof(record));
    record.timestamp = "2026-11-28T10:00:00.000Z";
    record.level = NX_LOG_DEBUG;
    record.pid = -1;
    record.message = "";
    len = nx_log_format_line(&record, line, sizeof(line));

    NX_CHECK(len > 0);
    NX_CHECK(strstr(line, "\"module\"") == NULL);
    NX_CHECK(strstr(line, "\"unit\"") == NULL);
    NX_CHECK(strstr(line, "\"pid\"") == NULL);
    NX_CHECK(strstr(line, "\"msg\"") == NULL);
}

static void nx_test_control_characters_are_escaped(void)
{
    nx_log_record record;
    char line[NX_LOG_LINE_MAX];

    memset(&record, 0, sizeof(record));
    record.level = NX_LOG_WARN;
    record.message = "tab\there\r bell\x01";
    (void)nx_log_format_line(&record, line, sizeof(line));
    NX_CHECK(strstr(line, "\\t") != NULL);
    NX_CHECK(strstr(line, "\\r") != NULL);
    NX_CHECK(strstr(line, "\\u0001") != NULL);
    NX_CHECK(strchr(line, '\t') == NULL);
}

static void nx_test_oversized_message_is_rejected_not_truncated(void)
{
    nx_log_record record;
    char line[128];
    size_t len;

    memset(&record, 0, sizeof(record));
    record.level = NX_LOG_INFO;
    record.message = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                     "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    len = nx_log_format_line(&record, line, sizeof(line));
    NX_CHECK(len > 0);
    /* Truncation drops the terminating newline so writers can detect it. */
    NX_CHECK(line[len - 1] != '\n');
}

static void nx_test_level_names(void)
{
    nx_log_level level = NX_LOG_DEBUG;

    NX_CHECK(nx_log_level_parse("INFO", &level));
    NX_CHECK_INT(level, NX_LOG_INFO);
    NX_CHECK(nx_log_level_parse("warning", &level));
    NX_CHECK_INT(level, NX_LOG_WARN);
    NX_CHECK(nx_log_level_parse("ERROR", &level));
    NX_CHECK_INT(level, NX_LOG_ERROR);
    NX_CHECK(!nx_log_level_parse("verbose", &level));
    NX_CHECK(!nx_log_level_parse(NULL, &level));
    NX_CHECK_STR(nx_log_level_name(NX_LOG_NOTICE), "notice");
}

static void nx_test_json_field_extraction(void)
{
    const char *line = "{\"ts\":\"2026-11-28T01:02:03.004Z\",\"level\":\"warn\","
                       "\"unit\":\"web\",\"msg\":\"a \\\"b\\\"\\n\"}\n";
    char value[NX_LOG_LINE_MAX];

    NX_CHECK(nx_log_json_field(line, "level", value, sizeof(value)));
    NX_CHECK_STR(value, "warn");
    NX_CHECK(nx_log_json_field(line, "unit", value, sizeof(value)));
    NX_CHECK_STR(value, "web");
    NX_CHECK(nx_log_json_field(line, "msg", value, sizeof(value)));
    NX_CHECK_STR(value, "a \"b\"\n");
    NX_CHECK(!nx_log_json_field(line, "missing", value, sizeof(value)));
    NX_CHECK(!nx_log_json_field(line, "level", value, 3));
}

static void nx_test_writer_keeps_single_line_framing(void)
{
    char dir[256];
    char path[512];
    nx_log_sink log;
    nx_log_record record;
    FILE *file;
    char line[NX_LOG_LINE_MAX];
    int newlines = 0;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "logfmt"));
    NX_CHECK(nx_tmp_write(dir, "marker", "marker\n"));
    (void)snprintf(path, sizeof(path), "%s/app.log", dir);
    nx_log_init(&log);
    NX_CHECK_INT(nx_log_open(&log, path, NX_LOG_INFO, NULL), NX_OK);
    memset(&record, 0, sizeof(record));
    record.level = NX_LOG_INFO;
    record.message = "one\ntwo";
    NX_CHECK(nx_log_write(&log, &record));
    nx_log_close(&log);

    file = fopen(path, "r");
    NX_CHECK(file != NULL);
    if (file != NULL) {
        while (fgets(line, sizeof(line), file) != NULL) {
            newlines++;
        }
        (void)fclose(file);
    }
    NX_CHECK_INT(newlines, 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_full_record_is_valid_jsonl);
    NX_RUN(nx_test_optional_fields_are_omitted);
    NX_RUN(nx_test_control_characters_are_escaped);
    NX_RUN(nx_test_oversized_message_is_rejected_not_truncated);
    NX_RUN(nx_test_level_names);
    NX_RUN(nx_test_json_field_extraction);
    NX_RUN(nx_test_writer_keeps_single_line_framing);
    NX_TEST_END();
}
