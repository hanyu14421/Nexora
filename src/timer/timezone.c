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
static int hash_localtime(const char *path, uint64_t *h)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    char buf[4096];
    ssize_t n;
    int rc = 1;

    if (fd < 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (fstat(fd, &st) != 0) {
        (void)close(fd);
        return -1;
    }
    *h = (*h ^ (uint64_t)st.st_dev) * 1099511628211ULL;
    *h = (*h ^ (uint64_t)st.st_ino) * 1099511628211ULL;
    *h = (*h ^ (uint64_t)st.st_mtime) * 1099511628211ULL;
    *h = (*h ^ (uint64_t)st.st_size) * 1099511628211ULL;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        ssize_t i;
        for (i = 0; i < n; i++) {
            *h = (*h ^ (unsigned char)buf[i]) * 1099511628211ULL;
        }
    }
    if (n < 0) {
        rc = -1;
    }
    (void)close(fd);
    return rc;
}

bool nx_timer_timezone_identity_at(const char *localtime_path, const char *timezone_path,
                                   uint64_t *out)
{
    uint64_t h = 1469598103934665603ULL;
    char buf[512];
    ssize_t n;
    FILE *f;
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
    f = fopen(timezone_path, "r");
    if (f != NULL) {
        while ((n = (ssize_t)fread(buf, 1, sizeof(buf), f)) > 0) {
            ssize_t i;
            for (i = 0; i < n; i++) {
                h = (h ^ (unsigned char)buf[i]) * 1099511628211ULL;
            }
        }
        if (ferror(f)) {
            (void)fclose(f);
            return false;
        }
        (void)fclose(f);
    } else if (errno != ENOENT) {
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
