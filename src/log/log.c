/* Sink lifecycle: open, filtering, size based rotation and record writes.
 *
 * Failure policy (see docs/logging.md):
 *   - a rotation that cannot complete leaves the current descriptor usable, so
 *     a filesystem error never costs the caller its log;
 *   - size accounting reads the descriptor with fstat(), so several processes
 *     appending to the same file agree on when to rotate;
 *   - a descriptor that points at an already rotated file is reopened before
 *     the next write, so a slow writer cannot keep filling the old file;
 *   - a write that ends up short marks the sink `partial_pending`, and the next
 *     write terminates the broken line first: JSONL framing survives an error.
 */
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

static uint64_t fd_size(int fd)
{
    struct stat st;

    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < 0) {
        return 0;
    }
    return (uint64_t)st.st_size;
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

static int open_append(const char *path, bool truncate)
{
    int flags = O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC;

    if (truncate) {
        flags |= O_TRUNC;
    }
    return open(path, flags, 0640);
}

nx_error nx_log_open(nx_log_sink *log, const char *path, nx_log_level min_level,
                     const char *unit_filter)
{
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
    fd = open_append(log->path, false);
    if (fd < 0) {
        log->path[0] = '\0';
        return (errno == EACCES || errno == EPERM) ? NX_ERR_PERMISSION : NX_ERR_IO;
    }
    log->fd = fd;
    log->owns_fd = true;
    log->max_bytes = NX_LOG_DEFAULT_MAX_BYTES;
    log->keep = NX_LOG_DEFAULT_KEEP;
    log->bytes_written = fd_size(fd);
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

/* Shift the history chain. Returns false when a rename failed; the caller then
 * keeps the old descriptor. */
static bool shift_history(nx_log_sink *log)
{
    char name[NX_LOG_PATH_MAX + 16];
    char other[NX_LOG_PATH_MAX + 16];
    unsigned i;

    rotated_name(log, log->keep, name, sizeof(name));
    if (unlink(name) != 0 && errno != ENOENT) {
        return false;
    }
    for (i = log->keep; i >= 2; i--) {
        rotated_name(log, i - 1, other, sizeof(other));
        rotated_name(log, i, name, sizeof(name));
        if (rename(other, name) != 0) {
            if (errno == ENOENT) {
                continue; /* no such generation yet */
            }
            return false;
        }
    }
    rotated_name(log, 1, name, sizeof(name));
    return rename(log->path, name) == 0;
}

nx_error nx_log_rotate(nx_log_sink *log)
{
    char lock_path[NX_LOG_PATH_MAX + 16];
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
    /* Never block the caller: a busy rotation lock means another process is
     * already rotating, and the write path retries on the next record. */
    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        (void)close(lock_fd);
        return (errno == EWOULDBLOCK) ? NX_ERR_CONFLICT : NX_ERR_IO;
    }
    if (log->keep == 0) {
        /* Truncate in place: the descriptor stays valid and empty. */
        fd = open_append(log->path, true);
        if (fd >= 0) {
            if (log->fd >= 0) {
                (void)close(log->fd);
            }
            log->fd = fd;
            log->bytes_written = 0;
            log->rotations++;
        }
        (void)flock(lock_fd, LOCK_UN);
        (void)close(lock_fd);
        return fd >= 0 ? NX_OK : NX_ERR_IO;
    }
    if (!shift_history(log)) {
        /* A failed rename leaves the current file still open and appendable;
         * reporting the error is enough, the descriptor is never dropped. */
        (void)flock(lock_fd, LOCK_UN);
        (void)close(lock_fd);
        return NX_ERR_IO;
    }
    fd = open_append(log->path, false);
    if (fd < 0) {
        char name[NX_LOG_PATH_MAX + 16];
        /* Restore the name so the still-open descriptor keeps appending to the
         * file the operator expects; without this the sink would write into
         * `<path>.1` while `<path>` stays missing. */
        rotated_name(log, 1, name, sizeof(name));
        if (rename(name, log->path) == 0) {
            log->bytes_written = fd_size(log->fd);
        }
        (void)flock(lock_fd, LOCK_UN);
        (void)close(lock_fd);
        return NX_ERR_IO;
    }
    (void)flock(lock_fd, LOCK_UN);
    (void)close(lock_fd);
    if (log->fd >= 0) {
        (void)close(log->fd);
    }
    log->fd = fd;
    log->owns_fd = true;
    log->bytes_written = 0;
    log->rotations++;
    return NX_OK;
}

/* Another process may have rotated while this descriptor stayed open: the
 * inode behind `log->path` is then different from ours, and appending would
 * silently grow a rotated file. */
static bool reopen_if_stale(nx_log_sink *log)
{
    struct stat fd_st;
    struct stat path_st;

    if (!sink_is_file(log) || log->fd < 0) {
        return true;
    }
    if (fstat(log->fd, &fd_st) != 0) {
        return true;
    }
    if (stat(log->path, &path_st) != 0) {
        return true;
    }
    if (fd_st.st_ino == path_st.st_ino && fd_st.st_dev == path_st.st_dev) {
        return true;
    }
    {
        int fd = open_append(log->path, false);

        if (fd < 0) {
            return false;
        }
        (void)close(log->fd);
        log->fd = fd;
        log->bytes_written = fd_size(fd);
    }
    return true;
}

/* Returns the number of bytes actually written; a value below `len` means the
 * record is incomplete on disk and must be terminated later. */
static size_t write_all(int fd, const char *buf, size_t len)
{
    size_t done = 0;

    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        done += (size_t)n;
    }
    return done;
}

bool nx_log_write(nx_log_sink *log, const nx_log_record *record)
{
    char line[NX_LOG_LINE_MAX];
    size_t len;
    size_t written;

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
    if (log->partial_pending) {
        /* Close the broken record before starting a new one. */
        if (write_all(log->fd, "\n", 1) != 1) {
            log->dropped++;
            return false;
        }
        log->partial_pending = false;
    }
    if (log->max_bytes > 0) {
        uint64_t size;

        if (!reopen_if_stale(log)) {
            log->dropped++;
            return false;
        }
        size = fd_size(log->fd);
        if (size > 0 && size + len > log->max_bytes) {
            /* A busy lock returns CONFLICT: the record is then appended to the
             * current file instead of being dropped, and the next record
             * re-evaluates the size. */
            (void)nx_log_rotate(log);
            size = fd_size(log->fd);
        }
        if (log->fd < 0) {
            log->dropped++;
            return false;
        }
        if (size == 0) {
            log->bytes_written = 0;
        }
    }
    written = write_all(log->fd, line, len);
    if (written != len) {
        /* Bytes before `written` are already on disk: keep the file parseable
         * by terminating the record on the next write. */
        if (written > 0) {
            log->partial_pending = true;
        }
        log->dropped++;
        return false;
    }
    log->written++;
    log->bytes_written = fd_size(log->fd);
    return true;
}
