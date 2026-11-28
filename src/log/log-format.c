#define _POSIX_C_SOURCE 200809L

#include "nexora/log/log.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool truncated;
} line_builder;

static void lb_raw(line_builder *lb, const char *text, size_t len)
{
    if (lb->truncated || text == NULL) {
        return;
    }
    if (lb->len + len >= lb->cap) {
        lb->truncated = true;
        if (lb->cap > 0) {
            lb->buf[lb->cap - 1] = '\0';
        }
        return;
    }
    memcpy(lb->buf + lb->len, text, len);
    lb->len += len;
    lb->buf[lb->len] = '\0';
}

static void lb_text(line_builder *lb, const char *text)
{
    if (text == NULL) {
        return;
    }
    lb_raw(lb, text, strlen(text));
}

/* JSON string body (without the surrounding quotes). Non-ASCII bytes are kept
 * as-is: the producer is expected to pass UTF-8, and re-encoding would make
 * the file no longer byte-for-byte grep-able. */
static void lb_json_escaped(line_builder *lb, const char *text)
{
    static const char hex[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)text;

    if (text == NULL) {
        return;
    }
    while (*p != '\0') {
        unsigned char ch = *p++;
        char esc[7];

        switch (ch) {
        case '"':
            lb_raw(lb, "\\\"", 2);
            break;
        case '\\':
            lb_raw(lb, "\\\\", 2);
            break;
        case '\b':
            lb_raw(lb, "\\b", 2);
            break;
        case '\f':
            lb_raw(lb, "\\f", 2);
            break;
        case '\n':
            lb_raw(lb, "\\n", 2);
            break;
        case '\r':
            lb_raw(lb, "\\r", 2);
            break;
        case '\t':
            lb_raw(lb, "\\t", 2);
            break;
        default:
            if (ch < 0x20 || ch == 0x7f) {
                esc[0] = '\\';
                esc[1] = 'u';
                esc[2] = '0';
                esc[3] = '0';
                esc[4] = hex[(ch >> 4) & 0x0f];
                esc[5] = hex[ch & 0x0f];
                esc[6] = '\0';
                lb_raw(lb, esc, 6);
            } else {
                lb_raw(lb, (const char *)&ch, 1);
            }
            break;
        }
    }
}

static void lb_key_string(line_builder *lb, const char *key, const char *value)
{
    if (value == NULL || value[0] == '\0') {
        return;
    }
    lb_text(lb, ",\"");
    lb_text(lb, key);
    lb_text(lb, "\":\"");
    lb_json_escaped(lb, value);
    lb_raw(lb, "\"", 1);
}

static void lb_key_uint(line_builder *lb, const char *key, uint64_t value)
{
    char digits[32];

    (void)snprintf(digits, sizeof(digits), "%llu", (unsigned long long)value);
    lb_text(lb, ",\"");
    lb_text(lb, key);
    lb_raw(lb, "\":", 2);
    lb_text(lb, digits);
}

static void append_timestamp(line_builder *lb, const char *timestamp)
{
    char stamp[40];
    struct timespec now;
    struct tm tm;

    if (timestamp != NULL && timestamp[0] != '\0') {
        lb_raw(lb, timestamp, strlen(timestamp));
        return;
    }
    if (clock_gettime(CLOCK_REALTIME, &now) != 0 || gmtime_r(&now.tv_sec, &tm) == NULL ||
        strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &tm) == 0) {
        lb_text(lb, "1970-01-01T00:00:00.000Z");
        return;
    }
    (void)snprintf(stamp + strlen(stamp), sizeof(stamp) - strlen(stamp), ".%03ldZ",
                   now.tv_nsec / 1000000L);
    lb_text(lb, stamp);
}

size_t nx_log_format_line(const nx_log_record *record, char *dst, size_t cap)
{
    line_builder lb;

    if (record == NULL || dst == NULL || cap == 0) {
        if (dst != NULL && cap > 0) {
            dst[0] = '\0';
        }
        return 0;
    }
    lb.buf = dst;
    lb.cap = cap;
    lb.len = 0;
    lb.truncated = false;
    dst[0] = '\0';

    lb_text(&lb, "{\"ts\":\"");
    append_timestamp(&lb, record->timestamp);
    lb_raw(&lb, "\"", 1);
    lb_text(&lb, ",\"level\":\"");
    lb_text(&lb, nx_log_level_name(record->level));
    lb_raw(&lb, "\"", 1);
    lb_key_string(&lb, "module", record->module);
    lb_key_string(&lb, "unit", record->unit);
    lb_key_string(&lb, "type", record->type);
    lb_key_string(&lb, "old", record->old_state);
    lb_key_string(&lb, "new", record->new_state);
    lb_key_string(&lb, "phase", record->phase);
    lb_key_string(&lb, "result", record->result);
    lb_key_string(&lb, "stream", record->stream);
    if (record->pid >= 0) {
        lb_key_uint(&lb, "pid", (uint64_t)record->pid);
    }
    if (record->has_request_id) {
        lb_key_uint(&lb, "request", record->request_id);
    }
    lb_key_string(&lb, "msg", record->message);
    if (!lb.truncated) {
        lb_raw(&lb, "}\n", 2);
    }
    return lb.len;
}

void nx_log_format_time_ms(uint64_t wall_ms, char *dst, size_t cap)
{
    char stamp[40];
    time_t seconds = (time_t)(wall_ms / 1000u);
    struct tm tm;

    if (dst == NULL || cap == 0) {
        return;
    }
    if (gmtime_r(&seconds, &tm) == NULL ||
        strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &tm) == 0) {
        (void)snprintf(dst, cap, "1970-01-01T00:00:00.000Z");
        return;
    }
    (void)snprintf(stamp + strlen(stamp), sizeof(stamp) - strlen(stamp), ".%03uZ",
                   (unsigned)(wall_ms % 1000u));
    (void)snprintf(dst, cap, "%s", stamp);
}

const char *nx_log_level_name(nx_log_level level)
{
    switch (level) {
    case NX_LOG_DEBUG:
        return "debug";
    case NX_LOG_INFO:
        return "info";
    case NX_LOG_NOTICE:
        return "notice";
    case NX_LOG_WARN:
        return "warn";
    case NX_LOG_ERROR:
        return "error";
    default:
        return "unknown";
    }
}

bool nx_log_level_parse(const char *text, nx_log_level *out)
{
    static const struct {
        const char *name;
        nx_log_level level;
    } names[] = {
        {"debug", NX_LOG_DEBUG}, {"info", NX_LOG_INFO},   {"notice", NX_LOG_NOTICE},
        {"warn", NX_LOG_WARN},   {"warning", NX_LOG_WARN}, {"error", NX_LOG_ERROR},
    };

    if (text == NULL || out == NULL) {
        return false;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcasecmp(text, names[i].name) == 0) {
            *out = names[i].level;
            return true;
        }
    }
    return false;
}
