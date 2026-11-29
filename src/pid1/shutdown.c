#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/shutdown.h"

#include <errno.h>
#include <stdbool.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <sys/reboot.h>
#include <unistd.h>

#include "nexora/pid1/environment.h"

typedef enum {
    INIT_SCOPE_UNKNOWN = 0,
    INIT_SCOPE_HOST,
    INIT_SCOPE_NAMESPACE
} init_scope;

static init_scope shutdown_scope(void)
{
    nx_pid1_identity identity;

    nx_pid1_identity_init(&identity);
    if (nx_pid1_identity_detect(NULL, NULL, &identity) != NX_OK) {
        return INIT_SCOPE_UNKNOWN;
    }
    if (identity.scope == NX_PID_SCOPE_HOST_INIT) {
        return INIT_SCOPE_HOST;
    }
    if (identity.scope == NX_PID_SCOPE_NAMESPACE_INIT) {
        return INIT_SCOPE_NAMESPACE;
    }
    return INIT_SCOPE_UNKNOWN;
}

nx_error nx_pid1_shutdown_mode_parse(const char *text, nx_pid1_shutdown_mode *mode)
{
    if (text == NULL || mode == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (strcmp(text, "poweroff") == 0) {
        *mode = NX_PID1_SHUTDOWN_POWEROFF;
    } else if (strcmp(text, "reboot") == 0) {
        *mode = NX_PID1_SHUTDOWN_REBOOT;
    } else if (strcmp(text, "halt") == 0) {
        *mode = NX_PID1_SHUTDOWN_HALT;
    } else {
        return NX_ERR_INVALID_ARGUMENT;
    }
    return NX_OK;
}

const char *nx_pid1_shutdown_mode_name(nx_pid1_shutdown_mode mode)
{
    switch (mode) {
    case NX_PID1_SHUTDOWN_POWEROFF:
        return "poweroff";
    case NX_PID1_SHUTDOWN_REBOOT:
        return "reboot";
    case NX_PID1_SHUTDOWN_HALT:
        return "halt";
    default:
        return "unknown";
    }
}

static void sync_with_timeout(unsigned timeout_ms)
{
    struct timespec tick = {0, 10000000};
    unsigned waited_ms = 0;
    pid_t child;

    if (timeout_ms == 0) {
        (void)sync();
        return;
    }
    child = fork();
    if (child == 0) {
        (void)sync();
        _exit(0);
    }
    if (child < 0) {
        /* A PID 1 shutdown must not gain an unbounded blocking path merely
         * because fork failed. Skip the flush and let reboot proceed. */
        (void)fprintf(stderr, "pid1: sync fork failed: %s; skipping sync\n",
                      strerror(errno));
        return;
    }
    for (;;) {
        int status;
        pid_t done = waitpid(child, &status, WNOHANG);

        if (done == child || (done < 0 && errno == ECHILD)) {
            return;
        }
        if (waited_ms >= timeout_ms) {
            /* SIGKILL may not complete for a task stuck in uninterruptible
             * I/O. Reap only if it becomes waitable; never block PID 1 here. */
            unsigned drain_ms = 0;
            (void)kill(child, SIGKILL);
            while (drain_ms < 1000) {
                done = waitpid(child, &status, WNOHANG);
                if (done == child || (done < 0 && errno == ECHILD)) {
                    return;
                }
                (void)nanosleep(&tick, NULL);
                drain_ms += 10;
            }
            return;
        }
        (void)nanosleep(&tick, NULL);
        waited_ms += 10;
    }
}

nx_error nx_pid1_shutdown_request(nx_pid1_shutdown_mode mode, unsigned timeout_ms)
{
    int command;
    int reboot_errno;

    if (getpid() != 1) {
        return NX_ERR_UNSUPPORTED;
    }
    switch (mode) {
    case NX_PID1_SHUTDOWN_POWEROFF:
        command = RB_POWER_OFF;
        break;
    case NX_PID1_SHUTDOWN_REBOOT:
        command = RB_AUTOBOOT;
        break;
    case NX_PID1_SHUTDOWN_HALT:
        command = RB_HALT_SYSTEM;
        break;
    default:
        return NX_ERR_INVALID_ARGUMENT;
    }

    /* Only a positively identified host init may run sync() or reboot(2).
     * A PID namespace init exits before either; an unknown scope refuses the
     * host-wide action rather than guessing that it is the host. */
    switch (shutdown_scope()) {
    case INIT_SCOPE_NAMESPACE:
        (void)fprintf(stderr, "pid1: %s in PID namespace; exiting container\n",
                      nx_pid1_shutdown_mode_name(mode));
        return NX_OK;
    case INIT_SCOPE_HOST:
        break;
    case INIT_SCOPE_UNKNOWN:
    default:
        (void)fprintf(stderr,
                      "pid1: cannot confirm host PID 1 scope; refusing %s\n",
                      nx_pid1_shutdown_mode_name(mode));
        return NX_ERR_UNSUPPORTED;
    }

    /* Filesystems need an explicit flush before reboot(). Bound it: a stuck
     * sync must not turn an orderly shutdown into an indefinite hang. */
    sync_with_timeout(timeout_ms);
    if (reboot(command) == 0) {
        /* SysV semantics: a successful reboot never returns. */
        return NX_ERR_IO;
    }
    reboot_errno = errno;
    (void)fprintf(stderr, "pid1: %s failed: %s; parking PID 1\n",
                  nx_pid1_shutdown_mode_name(mode), strerror(reboot_errno));
    for (;;) {
        (void)pause();
    }
}
