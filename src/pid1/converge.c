#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/shutdown.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NX_CONVERGE_CHILDREN_MAX 512

static void tick(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

/* /proc/1 is only PID 1 when procfs was mounted for our PID namespace. In a
 * nested namespace that inherited the host's /proc, it describes the host
 * init instead, so never use it for signalling decisions. */
static bool proc_is_own_namespace(void)
{
    struct stat self_ns;
    struct stat init_ns;

    if (stat("/proc/self/ns/pid", &self_ns) != 0 ||
        stat("/proc/1/ns/pid", &init_ns) != 0) {
        return false;
    }
    return self_ns.st_dev == init_ns.st_dev && self_ns.st_ino == init_ns.st_ino;
}

/* 0 = no children, >0 = child count, -1 = unreadable. */
static int child_count(void)
{
    FILE *f = fopen("/proc/1/task/1/children", "r");
    int count = 0;
    int pid;

    if (f == NULL) {
        return -1;
    }
    while (fscanf(f, "%d", &pid) == 1) {
        if (count < NX_CONVERGE_CHILDREN_MAX) {
            count++;
        }
    }
    (void)fclose(f);
    return count;
}

static void reap_children(size_t *reaped)
{
    int status;
    pid_t pid;

    do {
        pid = waitpid(-1, &status, WNOHANG);
    } while (pid < 0 && errno == EINTR);
    while (pid > 0) {
        if (reaped != NULL) {
            (*reaped)++;
        }
        do {
            pid = waitpid(-1, &status, WNOHANG);
        } while (pid < 0 && errno == EINTR);
    }
}

static bool any_other_process(void)
{
    if (kill(-1, 0) == 0) {
        return true;
    }
    return errno != ESRCH;
}

static bool wait_until_gone(unsigned timeout_ms, bool own_proc, size_t *reaped)
{
    unsigned waited = 0;

    while (waited <= timeout_ms) {
        int children;

        reap_children(reaped);
        if (!own_proc) {
            if (!any_other_process()) {
                return true;
            }
        } else {
            children = child_count();
            if (children == 0) {
                return true;
            }
            if (children < 0) {
                own_proc = false;
            }
        }
        if (waited == timeout_ms) {
            break;
        }
        tick(50);
        waited += 50;
    }
    return false;
}

nx_error nx_pid1_shutdown_converge(unsigned timeout_ms, size_t *reaped)
{
    bool own_proc;
    size_t count = 0;

    if (getpid() != 1) {
        return NX_ERR_UNSUPPORTED;
    }
    if (reaped != NULL) {
        *reaped = 0;
    }
    own_proc = proc_is_own_namespace();
    (void)kill(-1, SIGTERM);
    if (wait_until_gone(timeout_ms, own_proc, &count)) {
        if (reaped != NULL) {
            *reaped = count;
        }
        return NX_OK;
    }

    (void)kill(-1, SIGKILL);
    if (wait_until_gone(1000, own_proc, &count)) {
        if (reaped != NULL) {
            *reaped = count;
        }
        return NX_OK;
    }
    if (reaped != NULL) {
        *reaped = count;
    }
    return NX_ERR_IO;
}
