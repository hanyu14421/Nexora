#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/reaper.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static bool reaper_active;
static nx_pid1_reap_owned_fn reaper_owned;
static void *reaper_ctx;

/* waitid(..., WNOWAIT) always reports the first eligible child. If that child
 * is manager-owned, leaving it in place and breaking would hide every orphan
 * queued behind it. Enumerate /proc instead so manager-owned zombies can be
 * skipped without reaping them. */
static size_t reap_other_children(nx_error *result)
{
    FILE *f;
    long pid;
    size_t count = 0;

    f = fopen("/proc/1/task/1/children", "r");
    if (f == NULL) {
        *result = NX_ERR_IO;
        return 0;
    }
    for (;;) {
        int status;
        pid_t reaped;
        int rc = fscanf(f, "%ld", &pid);

        if (rc != 1) {
            break;
        }

        if (pid <= 1 || reaper_owned((pid_t)pid, reaper_ctx)) {
            continue;
        }
        do {
            reaped = waitpid((pid_t)pid, &status, WNOHANG);
        } while (reaped < 0 && errno == EINTR);
        if (reaped == (pid_t)pid) {
            count++;
        } else if (reaped < 0 && errno != ECHILD) {
            *result = NX_ERR_IO;
            break;
        }
    }
    if (ferror(f)) {
        *result = NX_ERR_IO;
    }
    (void)fclose(f);
    return count;
}

nx_error nx_pid1_reaper_start(nx_pid1_reap_owned_fn owned, void *ctx)
{
    if (getpid() != 1) {
        return NX_ERR_UNSUPPORTED;
    }
    if (owned == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    reaper_owned = owned;
    reaper_ctx = ctx;
    reaper_active = true;
    return NX_OK;
}

nx_error nx_pid1_reap_orphans(size_t *reaped)
{
    size_t count = 0;
    nx_error result = NX_OK;

    if (reaped == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (getpid() != 1) {
        return NX_ERR_UNSUPPORTED;
    }
    if (!reaper_active) {
        return NX_ERR_CONFLICT;
    }

    for (;;) {
        siginfo_t info;
        pid_t pid;
        int status;

        memset(&info, 0, sizeof(info));
        if (waitid(P_ALL, 0, &info, WEXITED | WNOHANG | WNOWAIT) != 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == ECHILD) {
                break;
            }
            result = NX_ERR_IO;
            break;
        }
        if (info.si_pid <= 0) {
            break;
        }
        if (reaper_owned(info.si_pid, reaper_ctx)) {
            /* The manager still owns this zombie. Leave it in place, but do
             * not let it hide orphans that waitid would report later. */
            count += reap_other_children(&result);
            break;
        }
        do {
            pid = waitpid(info.si_pid, &status, WNOHANG);
        } while (pid < 0 && errno == EINTR);
        if (pid == info.si_pid) {
            count++;
            continue;
        }
        if (pid == 0) {
            break;
        }
        if (errno == ECHILD) {
            continue; /* another owner reaped it; nothing for us to count */
        }
        result = NX_ERR_IO;
        break;
    }
    *reaped = count;
    return result;
}
