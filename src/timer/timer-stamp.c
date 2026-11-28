#define _POSIX_C_SOURCE 200809L

/* Persistent Timer stamp files: read, durable write and the crash-safety
 * boundary. Kept separate from the scheduling logic so the file protocol is
 * easy to audit and test. */
#include "timer-internal.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void stamp_path(const nx_timers *timers, const nx_timer_unit *unit, char *out, size_t cap)
{
    (void)snprintf(out, cap, "%s/%s.stamp", timers->state_dir, unit->name);
}

#define NX_STAMP_OK 0
#define NX_STAMP_MISSING 1
#define NX_STAMP_INVALID (-1)

int nx_timer_stamp_read(const nx_timers *timers, const nx_timer_unit *unit, time_t *stamp)
{
    char path[NX_TIMER_STAMP_MAX];
    char line[160];
    char *end = NULL;
    FILE *f;
    long long value;

    stamp_path(timers, unit, path, sizeof(path));
    f = fopen(path, "r");
    if (f == NULL) {
        return errno == ENOENT ? NX_STAMP_MISSING : NX_STAMP_INVALID;
    }
    if (fgets(line, sizeof(line), f) == NULL || ferror(f) != 0) {
        fclose(f);
        return NX_STAMP_INVALID;
    }
    errno = 0;
    value = strtoll(line, &end, 10);
    while (end != NULL && isspace((unsigned char)*end)) {
        end++;
    }
    if (errno == ERANGE || end == line || end == NULL || *end != '\0' || value < 0) {
        fclose(f);
        return NX_STAMP_INVALID;
    }
    {
        int ch;
        while ((ch = fgetc(f)) != EOF) {
            if (!isspace((unsigned char)ch)) {
                fclose(f);
                return NX_STAMP_INVALID;
            }
        }
        if (ferror(f) != 0) {
            fclose(f);
            return NX_STAMP_INVALID;
        }
    }
    {
        time_t converted = (time_t)value;
        if (converted < 0 || (long long)converted != value) {
            fclose(f);
            return NX_STAMP_INVALID;
        }
        *stamp = converted;
    }
    fclose(f);
    return NX_STAMP_OK;
}

static bool sync_parent_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    char dir[NX_TIMER_STAMP_MAX];
    int fd;
    bool ok;

    if (slash == NULL) {
        (void)snprintf(dir, sizeof(dir), ".");
    } else if (slash == path) {
        (void)snprintf(dir, sizeof(dir), "/");
    } else {
        size_t len = (size_t)(slash - path);
        if (len >= sizeof(dir)) {
            return false;
        }
        memcpy(dir, path, len);
        dir[len] = '\0';
    }
    fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    ok = fsync(fd) == 0;
    (void)close(fd);
    return ok;
}

/* Durable replace: write temp, fsync it, rename over the stamp, then fsync the
 * directory. Success here means "survives a crash to the extent the filesystem
 * provides"; rename alone is only an atomic-visibility guarantee. */
bool nx_timer_stamp_write(const nx_timers *timers, const nx_timer_unit *unit, time_t stamp)
{
    char path[NX_TIMER_STAMP_MAX];
    char tmp[NX_TIMER_STAMP_MAX + 8];
    FILE *f;

    stamp_path(timers, unit, path, sizeof(path));
    (void)snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "w");
    if (f == NULL) {
        return false;
    }
    {
        int written = fprintf(f, "%lld\n", (long long)stamp);
        int flushed = fflush(f);
        int synced = flushed == 0 ? fsync(fileno(f)) : -1;
        int closed = fclose(f);
        if (written < 0 || flushed != 0 || synced != 0 || closed != 0) {
            (void)unlink(tmp);
            return false;
        }
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    if (!sync_parent_dir(path)) {
        return false;
    }
    return true;
}

