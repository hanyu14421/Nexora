/* Read-side helper for the JSON Lines log format.
 *
 * This is a deliberately small, dependency-free reader: it filters lines from
 * a log file and either prints them unchanged (`json` mode) or renders a
 * compact human line. It never builds a second state machine; it only reads
 * what the writers produced.
 */
#ifndef NEXORA_LOG_QUERY_H
#define NEXORA_LOG_QUERY_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/log/log.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *path;      /* required */
    const char *unit;      /* NULL / "" = any */
    const char *module;    /* NULL / "" = any */
    bool has_min_level;
    nx_log_level min_level;
    const char *since;     /* ISO-8601 prefix compared lexicographically */
    const char *until;
    long tail;             /* < 0: all matching lines; >= 0: last N */
    bool follow;
    bool json;             /* print raw JSON instead of the human line */
} nx_log_query;

/* 0 on success, 1 on I/O or argument errors (message on stderr). */
int nx_log_query_run(const nx_log_query *query);

/* True when the line satisfies every active filter. */
bool nx_log_line_matches(const nx_log_query *query, const char *line);

/* Extract the string value of `key` from one JSON line. Handles the escapes the
 * writer emits. Returns false when the key is absent or the buffer is too small. */
bool nx_log_json_field(const char *line, const char *key, char *dst, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
