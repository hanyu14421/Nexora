/* Read-only configuration verification for unit files.
 *
 * The checker never starts, stops or activates anything: it parses Service,
 * Socket and Timer units and reports issues with file path, line, section and
 * directive. Nothing here creates runtime directories or touches /proc.
 *
 * Two layers are reported separately:
 *   - syntax: the shared unit parser (section/key/value structure);
 *   - semantics: required directives, kind/property consistency, dependency
 *     targets, ordering cycles, socket/timer service references.
 *
 * A "unverified" finding is neither a warning nor a pass: it marks something
 * the checker cannot decide in this environment (for example an ExecStart
 * binary that does not exist on this host). Unverified is not success.
 */
#ifndef NEXORA_CHECK_CHECK_H
#define NEXORA_CHECK_CHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include "nexora/activation/socket.h"
#include "nexora/common/error.h"
#include "nexora/config/unit.h"
#include "nexora/timer/timer.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_CHECK_ISSUE_MAX 192
/* Same ceiling as the manager: a directory the checker accepts must also fit
 * into NX_UNIT_MAX units at runtime. */
#define NX_CHECK_UNIT_MAX NX_UNIT_MAX
#define NX_CHECK_FILE_MAX 512
#define NX_CHECK_NAME_MAX 48
#define NX_CHECK_MSG_MAX 220
#define NX_CHECK_HINT_MAX 160

typedef enum {
    NX_CHECK_ERROR = 0,
    NX_CHECK_WARNING,
    NX_CHECK_UNVERIFIED
} nx_check_severity;

typedef struct {
    nx_check_severity severity;
    char file[NX_CHECK_FILE_MAX];
    int line;
    char unit[NX_CHECK_NAME_MAX];
    char section[16];
    char key[24];
    char message[NX_CHECK_MSG_MAX];
    char hint[NX_CHECK_HINT_MAX];
} nx_check_issue;

typedef struct {
    nx_check_issue issues[NX_CHECK_ISSUE_MAX];
    size_t count;      /* stored issues */
    size_t suppressed; /* issues dropped because the list was full */
    size_t files;      /* unit files the checker looked at */
    /* Totals are counted independently of storage: a truncated report must
     * never turn an error into a pass. */
    size_t errors_total;
    size_t warnings_total;
    size_t unverified_total;
} nx_check_report;

void nx_check_report_init(nx_check_report *report);

/* Append one finding. Returns false when the issue list is full; the drop is
 * counted in report->suppressed so a truncated report is never silent. The
 * severity totals keep counting regardless. */
bool nx_check_add(nx_check_report *report, nx_check_severity severity, const char *file, int line,
                  const char *unit, const char *section, const char *key, const char *message,
                  const char *hint);

/* Number of findings of one severity seen in total, including ones that could
 * not be stored. */
size_t nx_check_count(const nx_check_report *report, nx_check_severity severity);
const char *nx_check_severity_name(nx_check_severity severity);

/* Verify a single *.service / *.socket / *.timer file (no cross-unit checks). */
void nx_check_file(nx_check_report *report, const char *path);

/* Per-kind semantic layer for an already parsed unit. */
void nx_check_service_unit(const nx_unit *unit, const char *file, nx_check_report *report);
void nx_check_socket_unit(const nx_socket_unit *unit, const char *file,
                          nx_check_report *report);
void nx_check_timer_unit(const nx_timer_unit *unit, const char *file, nx_check_report *report);
void nx_check_target_unit(const nx_unit *unit, const char *file, nx_check_report *report);

/* Verify every unit file in a directory, then run cross-unit checks: missing
 * dependency targets, ordering cycles, Requires/Conflicts contradictions and
 * Socket/Timer Service= targets. */
void nx_check_dir(nx_check_report *report, const char *dir);

/* 0 when only warnings/unverified findings exist; 1 when any error does (even
 * one that was not stored because the report was full), or when strict mode
 * sees any warning. */
int nx_check_exit_code(const nx_check_report *report, bool strict);

void nx_check_print_text(const nx_check_report *report, FILE *out);
void nx_check_print_json(const nx_check_report *report, FILE *out);

/* `nx verify` front end. argv[0] is the subcommand name ("verify"). */
int nx_check_cli(int argc, char **argv);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_CHECK_CHECK_H */
