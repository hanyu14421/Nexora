#define _POSIX_C_SOURCE 200809L

/* Persistent Timer stamp files: read, durable write and the crash/trust
 * boundary. The state directory is treated as a potential attack surface:
 * every operation goes through a directory FD with O_NOFOLLOW, and temporary
 * files are created O_EXCL with a per-process unique name. */
#include "timer-internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned tmp_seq;

/* Open the state directory without following a symlink and verify that it is
 * a real directory owned by this effective user and not writable by others. */
static int open_state_dir(const char *dir)
{
    int fd;
    struct stat st;

    fd = open(dir, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        (void)close(fd);
        errno = EACCES;
        return -1;
    }
    return fd;
}

int nx_timer_state_dir_check(const char *dir)
{
    int fd = open_state_dir(dir);

    if (fd < 0) {
        return -1;
    }
    (void)close(fd);
    return 0;
}

int nx_timer_stamp_read(const nx_timers *timers, const nx_timer_unit *unit, time_t *stamp)
{
    char name[NX_TIMER_NAME_MAX + 8];
    char text[64];
    struct stat st;
    ssize_t n;
    int dfd;
    int fd;
    size_t used = 0;
    char *end = NULL;
    long long value;

    (void)snprintf(name, sizeof(name), "%s.stamp", unit->name);
    dfd = open_state_dir(timers->state_dir);
    if (dfd < 0) {
        return NX_STAMP_INVALID;
    }
    /* O_NONBLOCK keeps a FIFO/device planted at the stamp path from blocking
     * the whole Timer poll before fstat can reject it. */
    fd = openat(dfd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        int missing = errno == ENOENT;
        (void)close(dfd);
        return missing ? NX_STAMP_MISSING : NX_STAMP_INVALID;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid()) {
        (void)close(fd);
        (void)close(dfd);
        return NX_STAMP_INVALID;
    }
    while (used < sizeof(text) - 1) {
        n = read(fd, text + used, sizeof(text) - 1 - used);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            (void)close(fd);
            (void)close(dfd);
            return NX_STAMP_INVALID;
        }
        if (n == 0) {
            break;
        }
        used += (size_t)n;
    }
    if (used == sizeof(text) - 1) {
        char extra;
        do {
            n = read(fd, &extra, 1);
        } while (n < 0 && errno == EINTR);
        if (n != 0) {
            /* Extra byte or read error: either way the file is not the exact
             * bounded decimal stamp this reader accepts. */
            (void)close(fd);
            (void)close(dfd);
            return NX_STAMP_INVALID;
        }
    }
    (void)close(fd);
    (void)close(dfd);
    text[used] = '\0';

    errno = 0;
    value = strtoll(text, &end, 10);
    while (end != NULL && isspace((unsigned char)*end)) {
        end++;
    }
    if (errno == ERANGE || end == text || end == NULL || *end != '\0' || value < 0) {
        return NX_STAMP_INVALID;
    }
    {
        time_t converted = (time_t)value;
        if (converted < 0 || (long long)converted != value) {
            return NX_STAMP_INVALID;
        }
        *stamp = converted;
    }
    return NX_STAMP_OK;
}

/* Durable replace: unique temp created O_EXCL/O_NOFOLLOW, fsync, renameat over
 * the stamp, then fsync the directory. Success means "survives a crash to the
 * extent the filesystem provides"; rename alone is only atomic visibility. */
bool nx_timer_stamp_write(const nx_timers *timers, const nx_timer_unit *unit, time_t stamp)
{
    char name[NX_TIMER_NAME_MAX + 8];
    char tmp[128];
    char text[32];
    struct stat st;
    size_t len;
    int dfd;
    int fd;

    /* time_t before the epoch is not representable in the persisted
     * non-negative decimal format. Refuse it instead of writing a value that
     * the reader would later classify as malformed and disable the timer. */
    if (stamp < (time_t)0) {
        return false;
    }
    (void)snprintf(name, sizeof(name), "%s.stamp", unit->name);
    dfd = open_state_dir(timers->state_dir);
    if (dfd < 0) {
        return false;
    }
    /* A fixed, predictable temp path is not used: the name carries the pid and
     * a per-process counter, and O_EXCL refuses pre-existing nodes. */
    (void)snprintf(tmp, sizeof(tmp), ".%s.%ld.%u.tmp", name, (long)getpid(), ++tmp_seq);
    fd = openat(dfd, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        (void)close(dfd);
        return false;
    }
    len = (size_t)snprintf(text, sizeof(text), "%lld\n", (long long)stamp);
    {
        size_t written = 0;
        while (written < len) {
            ssize_t n = write(fd, text + written, len - written);
            if (n == 0) {
                break;
            }
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            written += (size_t)n;
        }
        /* Evaluate each step without short-circuiting: a failed write or
         * fsync must still close the descriptor exactly once, otherwise every
         * failed commit leaks an FD until the Manager runs out. */
        {
            int sync_rc = fsync(fd);
            int close_rc = close(fd);
            if (written != len || sync_rc != 0 || close_rc != 0) {
                (void)unlinkat(dfd, tmp, 0);
                (void)close(dfd);
                return false;
            }
        }
    }
    /* Never rename over a non-regular or foreign-owned node: a pre-created
     * symlink must not redirect the commit. */
    if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
        (!S_ISREG(st.st_mode) || st.st_uid != geteuid())) {
        (void)unlinkat(dfd, tmp, 0);
        (void)close(dfd);
        return false;
    }
    if (renameat(dfd, tmp, dfd, name) != 0) {
        (void)unlinkat(dfd, tmp, 0);
        (void)close(dfd);
        return false;
    }
    if (fsync(dfd) != 0) {
        (void)close(dfd);
        return false;
    }
    (void)close(dfd);
    return true;
}
