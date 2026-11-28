/* Issue storage, counting and the two report renderings (text / JSON Lines). */
#define _POSIX_C_SOURCE 200809L

#include "nexora/check/check.h"

#include <string.h>

void nx_check_report_init(nx_check_report *report)
{
    if (report == NULL) {
        return;
    }
    memset(report, 0, sizeof(*report));
}

static void copy_field(char *dst, size_t cap, const char *src)
{
    size_t n;

    if (dst == NULL || cap == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

bool nx_check_add(nx_check_report *report, nx_check_severity severity, const char *file, int line,
                  const char *unit, const char *section, const char *key, const char *message,
                  const char *hint)
{
    nx_check_issue *issue;

    if (report == NULL) {
        return false;
    }
    /* Totals are kept before the capacity check: a full report must still
     * drive the exit code and the summary. */
    switch (severity) {
    case NX_CHECK_ERROR:
        report->errors_total++;
        break;
    case NX_CHECK_WARNING:
        report->warnings_total++;
        break;
    case NX_CHECK_UNVERIFIED:
        report->unverified_total++;
        break;
    default:
        break;
    }
    if (report->count >= NX_CHECK_ISSUE_MAX) {
        report->suppressed++;
        return false;
    }
    issue = &report->issues[report->count++];
    memset(issue, 0, sizeof(*issue));
    issue->severity = severity;
    issue->line = line;
    copy_field(issue->file, sizeof(issue->file), file);
    copy_field(issue->unit, sizeof(issue->unit), unit);
    copy_field(issue->section, sizeof(issue->section), section);
    copy_field(issue->key, sizeof(issue->key), key);
    copy_field(issue->message, sizeof(issue->message), message);
    copy_field(issue->hint, sizeof(issue->hint), hint);
    return true;
}

const char *nx_check_severity_name(nx_check_severity severity)
{
    switch (severity) {
    case NX_CHECK_ERROR:
        return "error";
    case NX_CHECK_WARNING:
        return "warning";
    case NX_CHECK_UNVERIFIED:
        return "unverified";
    default:
        return "unknown";
    }
}

size_t nx_check_count(const nx_check_report *report, nx_check_severity severity)
{
    if (report == NULL) {
        return 0;
    }
    switch (severity) {
    case NX_CHECK_ERROR:
        return report->errors_total;
    case NX_CHECK_WARNING:
        return report->warnings_total;
    case NX_CHECK_UNVERIFIED:
        return report->unverified_total;
    default:
        return 0;
    }
}

int nx_check_exit_code(const nx_check_report *report, bool strict)
{
    if (report == NULL) {
        return 2;
    }
    if (nx_check_count(report, NX_CHECK_ERROR) > 0) {
        return 1;
    }
    if (strict && nx_check_count(report, NX_CHECK_WARNING) > 0) {
        return 1;
    }
    return 0;
}

/* "file:line: [error] Section: Key: message (hint)" */
void nx_check_print_text(const nx_check_report *report, FILE *out)
{
    size_t i;

    if (report == NULL || out == NULL) {
        return;
    }
    for (i = 0; i < report->count; i++) {
        const nx_check_issue *issue = &report->issues[i];
        if (issue->line > 0) {
            (void)fprintf(out, "%s:%d: [%s] ", issue->file, issue->line,
                          nx_check_severity_name(issue->severity));
        } else {
            (void)fprintf(out, "%s: [%s] ", issue->file,
                          nx_check_severity_name(issue->severity));
        }
        if (issue->section[0] != '\0') {
            (void)fprintf(out, "%s: ", issue->section);
        }
        if (issue->key[0] != '\0') {
            (void)fprintf(out, "%s: ", issue->key);
        }
        (void)fprintf(out, "%s", issue->message);
        if (issue->hint[0] != '\0') {
            (void)fprintf(out, " (%s)", issue->hint);
        }
        (void)fputc('\n', out);
    }
    if (report->suppressed > 0) {
        (void)fprintf(out, "note: %zu further issue(s) not stored (report limit %d)\n",
                      report->suppressed, NX_CHECK_ISSUE_MAX);
    }
    (void)fprintf(out, "summary: %zu unit file(s), %zu error(s), %zu warning(s), "
                       "%zu unverified\n",
                  report->files, nx_check_count(report, NX_CHECK_ERROR),
                  nx_check_count(report, NX_CHECK_WARNING),
                  nx_check_count(report, NX_CHECK_UNVERIFIED));
}

static void json_string(FILE *out, const char *text)
{
    const unsigned char *p = (const unsigned char *)text;

    (void)fputc('"', out);
    while (p != NULL && *p != '\0') {
        unsigned char c = *p++;

        if (c == '"' || c == '\\') {
            (void)fputc('\\', out);
            (void)fputc((int)c, out);
        } else if (c == '\n') {
            (void)fputs("\\n", out);
        } else if (c == '\r') {
            (void)fputs("\\r", out);
        } else if (c == '\t') {
            (void)fputs("\\t", out);
        } else if (c < 0x20) {
            (void)fprintf(out, "\\u%04x", (unsigned)c);
        } else {
            (void)fputc((int)c, out);
        }
    }
    (void)fputc('"', out);
}

void nx_check_print_json(const nx_check_report *report, FILE *out)
{
    size_t i;

    if (report == NULL || out == NULL) {
        return;
    }
    for (i = 0; i < report->count; i++) {
        const nx_check_issue *issue = &report->issues[i];

        (void)fputs("{\"severity\":", out);
        json_string(out, nx_check_severity_name(issue->severity));
        (void)fputs(",\"file\":", out);
        json_string(out, issue->file);
        (void)fprintf(out, ",\"line\":%d,\"unit\":", issue->line);
        json_string(out, issue->unit);
        (void)fputs(",\"section\":", out);
        json_string(out, issue->section);
        (void)fputs(",\"key\":", out);
        json_string(out, issue->key);
        (void)fputs(",\"message\":", out);
        json_string(out, issue->message);
        (void)fputs(",\"hint\":", out);
        json_string(out, issue->hint);
        (void)fputs("}\n", out);
    }
    (void)fprintf(out,
                  "{\"summary\":{\"files\":%zu,\"errors\":%zu,\"warnings\":%zu,"
                  "\"unverified\":%zu,\"suppressed\":%zu}}\n",
                  report->files, nx_check_count(report, NX_CHECK_ERROR),
                  nx_check_count(report, NX_CHECK_WARNING),
                  nx_check_count(report, NX_CHECK_UNVERIFIED), report->suppressed);
}
