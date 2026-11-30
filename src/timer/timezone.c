#define _GNU_SOURCE

#include "timer-internal.h"

#include <errno.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* 1 = hashed, 0 = absent, -1 = present but unreadable. One fd supplies both
 * metadata and content, so a concurrent replacement cannot split the two. */
static int hash_file_contents(const char *path, uint64_t *h, bool absent_ok)
{
    struct stat st;
    char buf[4096];
    ssize_t n;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);

    if (fd < 0) {
        return absent_ok && errno == ENOENT ? 0 : -1;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        (void)close(fd);
        return -1;
    }
    *h = (*h ^ (uint64_t)st.st_dev) * 1099511628211ULL;
    *h = (*h ^ (uint64_t)st.st_ino) * 1099511628211ULL;
    *h = (*h ^ (uint64_t)st.st_mtime) * 1099511628211ULL;
    *h = (*h ^ (uint64_t)st.st_size) * 1099511628211ULL;
    for (;;) {
        ssize_t i;
        n = read(fd, buf, sizeof(buf));
        if (n > 0) {
            for (i = 0; i < n; i++) {
                *h = (*h ^ (unsigned char)buf[i]) * 1099511628211ULL;
            }
            continue;
        }
        if (n == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        (void)close(fd);
        return -1;
    }
    (void)close(fd);
    return 1;
}

/* `localtime` is usually a symlink; follow it to the tzdata file and hash
 * both the link target and the file. O_NONBLOCK plus S_ISREG prevents a
 * planted FIFO from wedging timezone detection. */
static int hash_localtime(const char *path, uint64_t *h)
{
    return hash_file_contents(path, h, true);
}

bool nx_timer_timezone_identity_at(const char *localtime_path, const char *timezone_path,
                                   uint64_t *out)
{
    uint64_t h = 1469598103934665603ULL;
    char buf[512];
    ssize_t n;
    int local;

    if (out == NULL) {
        return false;
    }
    n = readlink(localtime_path, buf, sizeof(buf) - 1);
    if (n > 0) {
        size_t i;
        for (i = 0; i < (size_t)n; i++) {
            h = (h ^ (unsigned char)buf[i]) * 1099511628211ULL;
        }
    }
    /* Follow the link: replacing the tzdata file behind the same target
     * path must also invalidate the identity. fstat/read use one fd so a
     * concurrent replacement cannot split metadata from content. */
    local = hash_localtime(localtime_path, &h);
    if (local < 0) {
        return false;
    }
    if (hash_file_contents(timezone_path, &h, true) < 0) {
        return false;
    }
    *out = h;
    return true;
}

static _Atomic(nx_timer_identity_hook) identity_hook;

void nx_timer_set_identity_hook(nx_timer_identity_hook hook)
{
    atomic_store(&identity_hook, hook);
}

bool nx_timer_timezone_identity(uint64_t *out)
{
    nx_timer_identity_hook hook = atomic_load(&identity_hook);
    if (hook != NULL) {
        return hook(out);
    }
    return nx_timer_timezone_identity_at("/etc/localtime", "/etc/timezone", out);
}


static long (*tz_offset_hook)(time_t now);

void nx_timer_set_tz_offset_hook(long (*hook)(time_t now))
{
    tz_offset_hook = hook;
}

long nx_timer_local_tz_offset(time_t now)
{
    if (tz_offset_hook != NULL) {
        return tz_offset_hook(now);
    }
#if defined(__linux__)
    struct tm tm;
    if (localtime_r(&now, &tm) == NULL) {
        return 0;
    }
    return tm.tm_gmtoff;
#else
    (void)now;
    return 0;
#endif
}
