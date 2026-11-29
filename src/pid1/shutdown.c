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

static bool namespace_init(void)
{
    nx_pid1_identity identity;

    nx_pid1_identity_init(&identity);
    if (nx_pid1_identity_detect(NULL, NULL, &identity) != NX_OK) {
        return false; /* unknown is host-like: never return from PID 1 */
    }
    return identity.scope == NX_PID_SCOPE_NAMESPACE_INIT;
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
        (void)sync();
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

    /* A PID namespace init is a container's init, not the host's. Even when a
     * nested user namespace happens to grant CAP_SYS_BOOT, reboot() would
     * target the host kernel; never issue it from a namespace init. Exit
     * before sync too: sync() is system-wide and must not turn a container
     * shutdown into host-wide I/O. */
    if (namespace_init()) {
        (void)fprintf(stderr, "pid1: %s in PID namespace; exiting container\n",
                      nx_pid1_shutdown_mode_name(mode));
        return NX_OK;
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
