/* Structured, text-based logging.
 *
 * Records are serialized as one JSON object per line (JSON Lines). The format
 * is deliberately human readable and scriptable: a plain `grep`/`jq`/text
 * pipeline can consume it, and no proprietary binary reader is required.
 *
 * Writes never fail the caller: a failed or short write increments `dropped`
 * instead of returning an error on the lifecycle path. A short write marks the
 * sink as needing a terminator, so the next successful write closes the broken
 * record first and JSONL framing survives the error. Writes are direct
 * append(2) calls, so a slow disk can block the logging thread; callers keep
 * one record per call and watch `dropped` rather than assuming a queue.
 *
 * Rotation is size based and keeps a bounded number of rotated files. A sink
 * rotates under an advisory lock (`<path>.lock`); while another process holds
 * that lock the record is appended to the current file instead of being
 * dropped. Size accounting uses fstat() on the descriptor, and a descriptor
 * that points at an already rotated file is reopened before the next write, so
 * several processes appending to one file agree on when to rotate.
 */
#ifndef NEXORA_LOG_LOG_H
#define NEXORA_LOG_LOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_LOG_PATH_MAX 256
#define NX_LOG_UNIT_MAX 48
#define NX_LOG_MODULE_MAX 32
#define NX_LOG_LINE_MAX 1024
#define NX_LOG_DEFAULT_MAX_BYTES (4u * 1024u * 1024u)
#define NX_LOG_DEFAULT_KEEP 3

typedef enum {
    NX_LOG_DEBUG = 0,
    NX_LOG_INFO,
    NX_LOG_NOTICE,
    NX_LOG_WARN,
    NX_LOG_ERROR,
    NX_LOG_LEVEL_COUNT
} nx_log_level;

typedef struct {
    int fd;               /* -1 when closed; STDERR_FILENO for path "-" */
    bool owns_fd;
    char path[NX_LOG_PATH_MAX];
    nx_log_level min_level;
    char unit[NX_LOG_UNIT_MAX];       /* empty: no unit filter */
    char module[NX_LOG_MODULE_MAX];   /* empty: no module filter */
    uint64_t written;
    uint64_t dropped;
    uint64_t rotations;
    size_t max_bytes;     /* 0 disables size based rotation */
    unsigned keep;        /* number of rotated files retained */
    uint64_t bytes_written; /* last observed size of the current file */
    bool partial_pending; /* a short write left an unterminated record on disk */
} nx_log_sink;

/* One structured record. Unset optional strings are omitted from the output;
 * an empty string is omitted as well, so callers can pass "" freely. */
typedef struct {
    const char *timestamp; /* "2026-11-28T12:34:56.789Z"; NULL means now */
    nx_log_level level;
    const char *module;    /* source component, e.g. manager / socket / timer */
    const char *unit;
    const char *type;      /* record kind, e.g. state / operation / service-output */
    const char *old_state;
    const char *new_state;
    const char *phase;
    const char *result;
    const char *stream;    /* stdout / stderr when the record is service output */
    int pid;               /* < 0: omitted */
    bool has_request_id;
    uint64_t request_id;
    const char *message;
} nx_log_record;

void nx_log_init(nx_log_sink *log);

/* path: file path, "-"/NULL/"" for stderr. The default rotation policy is
 * NX_LOG_DEFAULT_MAX_BYTES / NX_LOG_DEFAULT_KEEP for real files. */
nx_error nx_log_open(nx_log_sink *log, const char *path, nx_log_level min_level,
                     const char *unit_filter);

/* max_bytes = 0 disables rotation; keep = 0 truncates in place on rotation. */
void nx_log_set_rotation(nx_log_sink *log, size_t max_bytes, unsigned keep);

void nx_log_set_filter(nx_log_sink *log, nx_log_level min_level, const char *unit_filter,
                       const char *module_filter);

void nx_log_close(nx_log_sink *log);

/* Append one record. Returns false only when the record could not be written
 * (a filtered record returns true and is simply skipped; see `written` /
 * `dropped` counters). It never returns nx_error on the hot path. */
bool nx_log_write(nx_log_sink *log, const nx_log_record *record);

/* Force one rotation. NX_ERR_UNSUPPORTED for non-file sinks, NX_ERR_CONFLICT
 * when another process holds the rotation lock, NX_ERR_IO on filesystem
 * errors. A failed rotation leaves the old descriptor open and keeps appending
 * there, so the caller never loses records because of a busy lock. */
nx_error nx_log_rotate(nx_log_sink *log);

/* Format a record as one JSON line. Returns the produced length (without the
 * trailing NUL); the line always ends with '\n' unless it was truncated. */
size_t nx_log_format_line(const nx_log_record *record, char *dst, size_t cap);

/* Parse "debug"/"info"/"notice"/"warn"/"error" (case insensitive). */
bool nx_log_level_parse(const char *text, nx_log_level *out);
const char *nx_log_level_name(nx_log_level level);

/* Render CLOCK_REALTIME milliseconds as "YYYY-MM-DDTHH:MM:SS.mmmZ". Used to
 * stamp a record with the time the event happened, not the time it was
 * drained from the queue. */
void nx_log_format_time_ms(uint64_t wall_ms, char *dst, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
