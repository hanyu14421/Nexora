#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/shutdown.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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

static bool kernel_or_dead_process(pid_t pid)
{
    char path[64];
    char byte;
    int fd;
    ssize_t n;

    (void)snprintf(path, sizeof(path), "/proc/%ld/cmdline", (long)pid);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        /* A hidden /proc entry is not proof of a dead process. Treat it as
         * live so a permission-restricted namespace never shortens the wait. */
        return false;
    }
    n = read(fd, &byte, 1);
    (void)close(fd);
    return n <= 0;
}

/* systemd's killall walks /proc after stopping everyone, instead of relying
 * on a blind kill(-1) that cannot exclude kernel threads or verify identity.
 * We do the same when /proc describes this PID namespace. */
static size_t signal_proc_members(int sig)
{
    DIR *dir;
    struct dirent *entry;
    size_t sent = 0;

    dir = opendir("/proc");
    if (dir == NULL) {
        return 0;
    }
    while ((entry = readdir(dir)) != NULL) {
        char *end = NULL;
        long pid;

        errno = 0;
        pid = strtol(entry->d_name, &end, 10);
        if (errno != 0 || end == entry->d_name || *end != '\0' ||
            pid <= 1 || pid == (long)getpid()) {
            continue;
        }
        if (kernel_or_dead_process((pid_t)pid)) {
            continue;
        }
        if (kill((pid_t)pid, sig) == 0) {
            sent++;
        }
    }
    (void)closedir(dir);
    return sent;
}

static bool any_other_process(void);

/* Freeze the namespace first so a process cannot fork while the /proc scan
 * runs. PID 1 is excluded by the kernel from kill(-1). Resume after the scan
 * so SIGTERM/SIGKILL can be delivered to stopped tasks. */
static void broadcast_signal(int sig)
{
    (void)kill(-1, SIGSTOP);
    if (proc_is_own_namespace()) {
        size_t sent = signal_proc_members(sig);

        /* An unreadable /proc is not proof that there is nobody left. Fall
         * back to the bounded namespace broadcast only in that case. */
        if (sent == 0 && any_other_process()) {
            (void)kill(-1, sig);
        }
    } else {
        /* Without our own /proc we cannot verify per-pid identity; keep the
         * bounded namespace broadcast, but still exclude PID 1 by kernel
         * semantics. */
        (void)kill(-1, sig);
    }
    (void)kill(-1, SIGCONT);
}

/* Count live processes other than PID 1 that /proc can see. Empty cmdline
 * means a kernel thread or an already-dead task; both are not kill targets. */
static size_t live_proc_count(void)
{
    DIR *dir;
    struct dirent *entry;
    size_t count = 0;

    dir = opendir("/proc");
    if (dir == NULL) {
        return SIZE_MAX;
    }
    while ((entry = readdir(dir)) != NULL) {
        char *end = NULL;
        long pid;

        errno = 0;
        pid = strtol(entry->d_name, &end, 10);
        if (errno != 0 || end == entry->d_name || *end != '\0' ||
            pid <= 1 || pid == (long)getpid()) {
            continue;
        }
        if (!kernel_or_dead_process((pid_t)pid)) {
            count++;
        }
    }
    (void)closedir(dir);
    return count;
}

/* Hidden /proc entries are invisible to the directory walk under hidepid,
 * but PID 1's own children file still lists direct children. Check both so a
 * permission-restricted /proc does not shorten the convergence wait. */
static int child_count(void)
{
    FILE *f = fopen("/proc/1/task/1/children", "r");
    int count = 0;
    int pid;
    int rc;

    if (f == NULL) {
        return -1;
    }
    while ((rc = fscanf(f, "%d", &pid)) == 1) {
        count++;
    }
    /* EOF after a valid list is the only success case. A read error or a
     * malformed token must not look like an empty child list. */
    if (rc != EOF || ferror(f)) {
        count = -1;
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
        size_t live;

        reap_children(reaped);
        if (!own_proc) {
            if (!any_other_process()) {
                return true;
            }
        } else {
            int children;

            live = live_proc_count();
            children = child_count();
            /* -1 means the children file was unreadable, not empty. Only an
             * explicit zero may shorten the convergence wait. */
            if (live == 0 && children == 0) {
                return true;
            }
            if (live == SIZE_MAX) {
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
    broadcast_signal(SIGTERM);
    if (wait_until_gone(timeout_ms, own_proc, &count)) {
        if (reaped != NULL) {
            *reaped = count;
        }
        return NX_OK;
    }

    broadcast_signal(SIGKILL);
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
