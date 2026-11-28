#define _POSIX_C_SOURCE 200809L

#include "nexora/log/log.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static void rotated_name(const nx_log_sink *log, unsigned index, char *dst, size_t cap)
{
    (void)snprintf(dst, cap, "%s.%u", log->path, index);
}

static bool sink_is_file(const nx_log_sink *log)
{
    return log->path[0] != '\0' && strcmp(log->path, "-") != 0;
}

void nx_log_init(nx_log_sink *log)
{
    if (log == NULL) {
        return;
    }
    memset(log, 0, sizeof(*log));
    log->fd = -1;
    log->min_level = NX_LOG_INFO;
    log->max_bytes = 0;
    log->keep = 0;
}

void nx_log_set_rotation(nx_log_sink *log, size_t max_bytes, unsigned keep)
{
    if (log == NULL) {
        return;
    }
    log->max_bytes = max_bytes;
    log->keep = keep;
}

nx_error nx_log_open(nx_log_sink *log, const char *path, nx_log_level min_level,
                     const char *unit_filter)
{
    struct stat st;
    int fd;

    if (log == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_log_close(log);
    nx_log_init(log);
    log->min_level = min_level;
    if (unit_filter != NULL) {
        (void)snprintf(log->unit, sizeof(log->unit), "%s", unit_filter);
    }
    if (path == NULL || path[0] == '\0' || strcmp(path, "-") == 0) {
        log->fd = STDERR_FILENO;
        log->owns_fd = false;
        return NX_OK;
    }
    if (strlen(path) >= NX_LOG_PATH_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    (void)snprintf(log->path, sizeof(log->path), "%s", path);
    /* Store the per-sink policy in the sink so a restart of the process
     * inherits the same limits as the configuration that opened it. */
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NONBLOCK, 0640);
    if (fd < 0) {
        log->path[0] = '\0';
        return (errno == EACCES || errno == EPERM) ? NX_ERR_PERMISSION : NX_ERR_IO;
    }
    log->fd = fd;
    log->owns_fd = true;
    log->max_bytes = NX_LOG_DEFAULT_MAX_BYTES;
    log->keep = NX_LOG_DEFAULT_KEEP;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        log->bytes_written = (uint64_t)st.st_size;
    }
    return NX_OK;
}

void nx_log_set_filter(nx_log_sink *log, nx_log_level min_level, const char *unit_filter,
                       const char *module_filter)
{
    if (log == NULL) {
        return;
    }
    log->min_level = min_level;
    log->unit[0] = '\0';
    log->module[0] = '\0';
    if (unit_filter != NULL && unit_filter[0] != '\0') {
        (void)snprintf(log->unit, sizeof(log->unit), "%s", unit_filter);
    }
    if (module_filter != NULL && module_filter[0] != '\0') {
        (void)snprintf(log->module, sizeof(log->module), "%s", module_filter);
    }
}

void nx_log_close(nx_log_sink *log)
{
    if (log == NULL) {
        return;
    }
    if (log->owns_fd && log->fd >= 0) {
        (void)close(log->fd);
    }
    log->fd = -1;
    log->owns_fd = false;
}

nx_error nx_log_rotate(nx_log_sink *log)
{
    char lock_path[NX_LOG_PATH_MAX + 8];
    char name[NX_LOG_PATH_MAX + 8];
    char other[NX_LOG_PATH_MAX + 8];
    unsigned i;
    int lock_fd;
    int fd;

    if (log == NULL || !sink_is_file(log) || !log->owns_fd) {
        return NX_ERR_UNSUPPORTED;
    }
    (void)snprintf(lock_path, sizeof(lock_path), "%s.lock", log->path);
    lock_fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0640);
    if (lock_fd < 0) {
        return NX_ERR_IO;
    }
    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        (void)close(lock_fd);
        return NX_ERR_CONFLICT;
    }
    if (log->fd >= 0) {
        (void)close(log->fd);
        log->fd = -1;
    }
    if (log->keep == 0) {
        /* No history requested: truncate in place. */
        fd = open(log->path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC | O_NONBLOCK,
                  0640);
    } else {
        rotated_name(log, log->keep, name, sizeof(name));
        (void)unlink(name);
        for (i = log->keep - 1; i >= 1; i--) {
            rotated_name(log, i, other, sizeof(other));
            rotated_name(log, i + 1, name, sizeof(name));
            (void)rename(other, name);
        }
        rotated_name(log, 1, name, sizeof(name));
        (void)rename(log->path, name);
        fd = open(log->path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NONBLOCK, 0640);
    }
    (void)flock(lock_fd, LOCK_UN);
    (void)close(lock_fd);
    if (fd < 0) {
        return NX_ERR_IO;
    }
    log->fd = fd;
    log->owns_fd = true;
    log->bytes_written = 0;
    log->rotations++;
    return NX_OK;
}

bool nx_log_write(nx_log_sink *log, const nx_log_record *record)
{
    char line[NX_LOG_LINE_MAX];
    size_t len;
    ssize_t written;

    if (log == NULL || record == NULL || log->fd < 0) {
        return false;
    }
    /* Filtering is not a failure: the record is deliberately skipped. */
    if (record->level < log->min_level) {
        return true;
    }
    if (log->unit[0] != '\0' && (record->unit == NULL ||
                                 strcmp(log->unit, record->unit) != 0)) {
        return true;
    }
    if (log->module[0] != '\0' && (record->module == NULL ||
                                   strcmp(log->module, record->module) != 0)) {
        return true;
    }
    len = nx_log_format_line(record, line, sizeof(line));
    if (len == 0 || line[len - 1] != '\n') {
        /* A truncated line would break JSON Lines framing. */
        log->dropped++;
        return false;
    }
    if (log->max_bytes > 0 && log->bytes_written > 0 &&
        log->bytes_written + len > log->max_bytes) {
        /* A busy lock or a filesystem error must not lose this record: keep
         * writing to the already open descriptor. */
        (void)nx_log_rotate(log);
        if (log->fd < 0) {
            log->dropped++;
            return false;
        }
    }
    do {
        written = write(log->fd, line, len);
    } while (written < 0 && errno == EINTR);
    if (written < 0 || (size_t)written != len) {
        log->dropped++;
        return false;
    }
    log->written++;
    log->bytes_written += (uint64_t)len;
    return true;
}
