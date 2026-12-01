#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/service/process.h"
#include "nexora/service/exec-prefix.h"
#include "process_internal.h"

#include <dirent.h>
#include <stdatomic.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

void nx_proc_init(nx_proc *proc)
{
    if (proc == NULL) {
        return;
    }
    memset(proc, 0, sizeof(*proc));
    proc->pid = -1;
}

static _Atomic(unsigned) spawn_child_delay_ms;

void nx_proc_set_spawn_child_delay_ms(unsigned delay_ms)
{
    atomic_store(&spawn_child_delay_ms, delay_ms);
}

static bool plan_has_target(const nx_fd_plan *plan, int fd)
{
    size_t i;
    for (i = 0; i < plan->count; i++) {
        if (plan->bindings[i].target_fd == fd) {
            return true;
        }
    }
    return false;
}

/* One descriptor mapping algorithm for every activation packet. Sources are
 * first moved above the target range so overlapping source/target numbers
 * cannot corrupt each other, then dup2()'d into place. */
static int child_apply_plan(const nx_fd_plan *plan)
{
    int tmp[NX_ACTIVATION_FD_MAX];
    size_t i;
    int base = 10 + (int)plan->count;
    char buf[32];
    char joined[512];

    if (plan->count > NX_ACTIVATION_FD_MAX) {
        return EINVAL;
    }
    /* Clear a stale inherited LISTEN_PID so it cannot be mistaken for ours. */
    (void)unsetenv("LISTEN_PID");
    for (i = 0; i < plan->count; i++) {
        if (plan->bindings[i].source_fd < 0) {
            return EINVAL;
        }
        tmp[i] = fcntl(plan->bindings[i].source_fd, F_DUPFD, base);
        if (tmp[i] < 0) {
            int e = errno;
            while (i > 0) {
                close(tmp[--i]);
            }
            return e;
        }
    }
    for (i = 0; i < plan->count; i++) {
        if (dup2(tmp[i], plan->bindings[i].target_fd) < 0) {
            int e = errno;
            size_t j;
            for (j = i; j < plan->count; j++) {
                close(tmp[j]);
            }
            return e;
        }
        close(tmp[i]);
        if (plan->bindings[i].source_fd >= 3 &&
            !plan_has_target(plan, plan->bindings[i].source_fd)) {
            close(plan->bindings[i].source_fd);
        }
    }
    if (!plan->export_env || plan->listen_count == 0) {
        (void)unsetenv("LISTEN_FDS");
        (void)unsetenv("LISTEN_FDNAMES");
        return 0;
    }
    (void)snprintf(buf, sizeof(buf), "%zu", plan->listen_count);
    if (setenv("LISTEN_FDS", buf, 1) != 0) {
        return errno;
    }
    joined[0] = '\0';
    {
        size_t used = 0;
        size_t seen = 0;
        for (i = 0; i < plan->count && seen < plan->listen_count; i++) {
            int n;
            if (!plan->bindings[i].listen) {
                continue;
            }
            n = snprintf(joined + used, sizeof(joined) - used, "%s%s",
                         used == 0 ? "" : ":", plan->bindings[i].name);
            if (n < 0 || (size_t)n >= sizeof(joined) - used) {
                break;
            }
            used += (size_t)n;
            seen++;
        }
    }
    if (setenv("LISTEN_FDNAMES", joined, 1) != 0) {
        return errno;
    }
    return 0;
}

nx_error nx_proc_spawn_internal(const char *command, nx_proc *proc, unsigned timeout_ms,
                                const nx_fd_plan *plan, int stdout_fd, int stderr_fd,
                                const char *run_in_cgroup,
                                const nx_proc_spawn_options *options)
{
    pid_t pid;
    int pipe_fds[2];
    int err = 0;
    struct nx_proc_containment *containment;
    nx_exec_command exec_command;

    if (proc == NULL || command == NULL || command[0] == '\0' || plan == NULL ||
        plan->count > NX_ACTIVATION_FD_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (nx_exec_command_parse(command, &exec_command) != NX_OK) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_proc_init(proc);
    /* An explicit run-in-cgroup is dinit-compatible placement into an
     * existing cgroup, not automatic private containment: no creation, no
     * cleanup, no cgroup.kill tracking. null/empty keeps the automatic v2
     * containment path unchanged. */
    containment = (run_in_cgroup != NULL && run_in_cgroup[0] != '\0')
                      ? NULL
                      : nx_proc_containment_create();
    if (pipe2(pipe_fds, O_CLOEXEC) != 0) {
        nx_proc_destroy_or_retain(0, containment);
        return NX_ERR_IO;
    }
    pid = fork();
    if (pid < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        nx_proc_destroy_or_retain(0, containment);
        return NX_ERR_IO;
    }
    if (pid == 0) {
        int handoff;
        close(pipe_fds[0]);
        /* The child verifies its own process group. The parent-side call below
         * is only a race-reduction attempt; it cannot be authoritative because
         * the child may already have exec'd. */
        if (setpgid(0, 0) != 0) {
            err = errno;
        }
        {
            unsigned delay_ms = atomic_load(&spawn_child_delay_ms);
            if (err == 0 && delay_ms > 0) {
                struct timespec ts = {(time_t)(delay_ms / 1000u),
                                      (long)(delay_ms % 1000u) * 1000000L};
                while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
                }
            }
        }
        (void)signal(SIGPIPE, SIG_DFL);
        /* Enter the configured existing cgroup (or automatic containment)
         * before exec and before the shell can fork. */
        if (err == 0 && run_in_cgroup != NULL && run_in_cgroup[0] != '\0') {
            if (nx_proc_enter_cgroup(run_in_cgroup) != NX_OK) {
                err = EIO;
            }
        } else if (err == 0 && containment != NULL &&
                   nx_proc_containment_attach(containment, getpid()) != NX_OK) {
            err = EIO;
        }
        if (err == 0 && (stdout_fd >= 0 || stderr_fd >= 0)) {
            int out = stdout_fd >= 0 ? stdout_fd : STDERR_FILENO;
            int errfd = stderr_fd >= 0 ? stderr_fd : STDERR_FILENO;
            if (dup2(out, STDOUT_FILENO) < 0 || dup2(errfd, STDERR_FILENO) < 0) {
                err = errno;
            }
            if (stdout_fd >= 0 && stdout_fd != STDOUT_FILENO && stdout_fd != STDERR_FILENO) {
                close(stdout_fd);
            }
            if (stderr_fd >= 0 && stderr_fd != STDOUT_FILENO && stderr_fd != STDERR_FILENO &&
                stderr_fd != stdout_fd) {
                close(stderr_fd);
            }
        }
        if (err == 0 && nx_proc_apply_options(options) != NX_OK) {
            err = EINVAL;
        }
        handoff = err == 0 ? child_apply_plan(plan) : err;
        if (handoff != 0) {
            err = handoff;
        } else if (err == 0) {
            err = nx_exec_child_exec(&exec_command);
        }
        {
            ssize_t written = write(pipe_fds[1], &err, sizeof(err));
            (void)written;
        }
        _exit(127);
    }
    close(pipe_fds[1]);
    (void)setpgid(pid, pid);
    for (;;) {
        struct pollfd pfd;
        int pr;

        pfd.fd = pipe_fds[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, timeout_ms == 0 ? -1 : (int)timeout_ms);
        if (pr < 0 && errno == EINTR) {
            continue;
        }
        if (pr < 0) {
            close(pipe_fds[0]);
            nx_proc_abort_spawn_child(pid, containment);
            return NX_ERR_IO;
        }
        if (pr == 0) {
            close(pipe_fds[0]);
            nx_proc_abort_spawn_child(pid, containment);
            return NX_ERR_TIMEOUT;
        }
        break;
    }
    {
        ssize_t handshake;
        do {
            handshake = read(pipe_fds[0], &err, sizeof(err));
        } while (handshake < 0 && errno == EINTR);
        if (handshake < 0 || handshake > 0) {
            close(pipe_fds[0]);
            nx_proc_abort_spawn_child(pid, containment);
            return NX_ERR_IO;
        }
    }
    close(pipe_fds[0]);
    proc->pid = pid;
    proc->active = true;
    proc->exited = false;
    proc->containment = containment;
    return NX_OK;
}

bool nx_proc_poll(nx_proc *proc)
{
    siginfo_t info;

    if (proc == NULL || !proc->active) {
        return false;
    }
    memset(&info, 0, sizeof(info));
    if (waitid(P_PID, (id_t)proc->pid, &info, WEXITED | WNOHANG | WNOWAIT) != 0) {
        if (errno == ECHILD) {
            /* The host auto-reaped it (SIG_IGN/SA_NOCLDWAIT) or another
             * component took it. This is not proof that the group is gone. */
            proc->active = false;
            proc->exited = true;
            proc->reaped = true;
            proc->identity_lost = true;
            proc->signaled = false;
            proc->signal = 0;
            proc->code = -1;
            return true;
        }
        return false;
    }
    if (info.si_pid == 0) {
        return false;
    }
    proc->active = false;
    proc->exited = true;
    proc->reaped = false;
    if (info.si_code == CLD_EXITED) {
        proc->signaled = false;
        proc->signal = 0;
        proc->code = info.si_status;
    } else {
        proc->signaled = true;
        proc->signal = info.si_status;
        proc->code = -1;
    }
    return true;
}

static _Atomic(nx_proc_cleanup_hook) cleanup_hook;

void nx_proc_set_cleanup_hook(nx_proc_cleanup_hook hook)
{
    atomic_store(&cleanup_hook, hook);
}

static nx_error destroy_containment(struct nx_proc_containment *containment)
{
    nx_proc_cleanup_hook hook = atomic_load(&cleanup_hook);
    if (hook != NULL) {
        return hook();
    }
    return nx_proc_containment_destroy(containment);
}

void nx_proc_reap(nx_proc *proc)
{
    int status = 0;
    pid_t r;

    if (proc == NULL || proc->pid <= 0 || !proc->exited) {
        return;
    }
    if (proc->reaped) {
        /* The leader was already collected. Cleanup is only valid once the
         * containment is empty; callers invoke reap again at that point. */
        if (proc->containment != NULL) {
            nx_proc_group_quiescence state = nx_proc_containment_state(
                proc->containment, proc->identity_lost ? 0 : proc->pid);
            if ((state == NX_PROC_GROUP_EMPTY_KERNEL ||
                 state == NX_PROC_GROUP_EMPTY_BEST_EFFORT) &&
                destroy_containment(proc->containment) == NX_OK) {
                proc->containment = NULL;
            }
        }
        return;
    }
    do {
        r = waitpid(proc->pid, &status, 0);
    } while (r < 0 && errno == EINTR);
    if (r == proc->pid) {
        proc->active = false;
        proc->reaped = true;
        proc->identity_lost = false;
        if (destroy_containment(proc->containment) == NX_OK) {
            proc->containment = NULL;
        }
    } else if (r < 0 && errno == ECHILD) {
        /* Already reaped outside our wait ownership. Keep the group record
         * observable, but never signal the now-unstable numeric PGID. The
         * containment is retained until the cgroup is observed empty. */
        proc->active = false;
        proc->reaped = true;
        proc->identity_lost = true;
    }
}

static nx_proc_scan_hook scan_hook;
static nx_proc_scan_observer scan_observer;

void nx_proc_set_scan_hook(nx_proc_scan_hook hook)
{
    scan_hook = hook;
}

void nx_proc_set_scan_observer(nx_proc_scan_observer observer)
{
    scan_observer = observer;
}

static void scan_sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static nx_proc_group_scan scan_group_once(pid_t pgid, pid_t exclude)
{
    DIR *dir;
    struct dirent *ent;
    bool unknown = false;

    if (scan_hook != NULL) {
        return scan_hook(pgid, exclude);
    }
    dir = opendir("/proc");
    if (dir == NULL) {
        return NX_PROC_SCAN_UNKNOWN;
    }
    for (;;) {
        errno = 0;
        ent = readdir(dir);
        if (ent == NULL) {
            if (errno != 0) {
                unknown = true;
            }
            break;
        }
        char path[300];
        char buf[512];
        char *end = NULL;
        char *tail;
        FILE *f;
        long pid;
        char state = 0;
        int ppid = 0;
        int pgrp = 0;

        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') {
            continue;
        }
        errno = 0;
        pid = strtol(ent->d_name, &end, 10);
        if (errno != 0 || end == ent->d_name || *end != '\0' ||
            (exclude > 0 && pid == (long)exclude) || pid <= 0) {
            continue;
        }
        (void)snprintf(path, sizeof(path), "/proc/%ld/stat", pid);
        f = fopen(path, "r");
        if (f == NULL) {
            if (errno != ENOENT) {
                unknown = true;
            }
            continue;
        }
        errno = 0;
        if (fgets(buf, sizeof(buf), f) == NULL) {
            if (errno != ENOENT && errno != ESRCH) {
                unknown = true;
            }
            (void)fclose(f);
            continue;
        }
        (void)fclose(f);
        tail = strrchr(buf, ')');
        if (tail == NULL) {
            unknown = true;
            continue;
        }
        if (sscanf(tail + 2, "%c %d %d", &state, &ppid, &pgrp) != 3) {
            unknown = true;
            continue;
        }
        (void)ppid;
        if (pgrp == (int)pgid) {
            /* A zombie still carries the PGID but cannot execute or fork;
             * treat it as quiescent instead of pinning the group forever. */
            if (state == 'Z' || state == 'X') {
                continue;
            }
            (void)closedir(dir);
            return NX_PROC_SCAN_MEMBER;
        }
    }
    (void)closedir(dir);
    return unknown ? NX_PROC_SCAN_UNKNOWN : NX_PROC_SCAN_EMPTY;
}

static nx_proc_group_quiescence scan_fallback(pid_t pgid, pid_t exclude)
{
    nx_proc_group_scan first;
    nx_proc_group_scan second;

    first = scan_group_once(pgid, exclude);
    if (scan_observer != NULL) {
        scan_observer(pgid, exclude, first, 1u);
    }
    if (first != NX_PROC_SCAN_EMPTY) {
        return NX_PROC_GROUP_UNKNOWN;
    }
    /* /proc is not an atomic snapshot. A finite number of passes narrows but
     * cannot close the concurrent-fork window; callers get BEST_EFFORT, never
     * a kernel-confirmed result. Any unknown observation is conservatively
     * retained. */
    scan_sleep_ms(5);
    second = scan_group_once(pgid, exclude);
    if (scan_observer != NULL) {
        scan_observer(pgid, exclude, second, 2u);
    }
    if (second != NX_PROC_SCAN_EMPTY) {
        return NX_PROC_GROUP_UNKNOWN;
    }
    return NX_PROC_GROUP_EMPTY_BEST_EFFORT;
}

static bool leader_identity_live(const nx_proc *proc)
{
    return proc->active && !proc->exited;
}

nx_error nx_proc_signal(nx_proc *proc, int sig)
{
    if (proc == NULL || proc->pid <= 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (proc->reaped && !proc->identity_lost) {
        return NX_ERR_IO;
    }
    /* SIGKILL must cover the containment boundary, not only the original
     * process group: a service may setpgid()/setsid() a descendant, which
     * would escape kill(-pgid) while remaining in the cgroup. */
    if (sig == SIGKILL && proc->containment != NULL) {
        return nx_proc_containment_kill(proc->containment);
    }
    if (proc->reaped || proc->identity_lost) {
        return NX_ERR_IO;
    }
    /* An observed-but-unreaped leader, including a zombie, still pins the
     * original PGID, so signaling the group is safe. A reaped leader has no
     * stable identity and was rejected above. */
    if (kill(-proc->pid, sig) == 0) {
        return NX_OK;
    }
    if (errno == ESRCH) {
        /* No such group: either the tree is gone, or setpgid lost the race.
         * Only the latter may fall back to the leader PID, and only while
         * that PID is still our tracked, unreaped child. After reaping, the
         * number may have been recycled by an unrelated process. */
        if (!leader_identity_live(proc)) {
            return NX_OK;
        }
        if (kill(proc->pid, sig) == 0 || errno == ESRCH) {
            return NX_OK;
        }
    }
    return NX_ERR_IO;
}

nx_proc_group_quiescence nx_proc_group_state(const nx_proc *proc)
{
    if (proc == NULL || proc->pid <= 0) {
        return NX_PROC_GROUP_UNKNOWN;
    }
    if (proc->reaped && !proc->identity_lost && proc->containment == NULL) {
        return NX_PROC_GROUP_EMPTY_KERNEL;
    }
    if (proc->identity_lost && proc->containment == NULL) {
        return scan_fallback(proc->pid, 0);
    }
    if (!proc->exited && !proc->identity_lost) {
        /* The leader still owns both the PGID and the containment; either
         * boundary makes the group observably alive. */
        return NX_PROC_GROUP_LIVE;
    }
    if (proc->containment != NULL) {
        nx_proc_group_quiescence cgroup = nx_proc_containment_state(
            proc->containment, proc->identity_lost ? 0 : proc->pid);

        if (cgroup == NX_PROC_GROUP_EMPTY_BEST_EFFORT) {
            /* The cgroup is cooperative: a service may have migrated itself
             * (and descendants that kept the same PGID) to a writable
             * ancestor/sibling. Cross-check the original PGID before calling
             * the tree empty. A migrated task that also called setsid()
             * remains outside what this best-effort path can observe. */
            nx_proc_group_quiescence scan =
                scan_fallback(proc->pid, proc->identity_lost ? 0 : proc->pid);
            return scan == NX_PROC_GROUP_EMPTY_BEST_EFFORT ? cgroup : scan;
        }
        return cgroup;
    }
    return scan_fallback(proc->pid, proc->identity_lost ? 0 : proc->pid);
}

bool nx_proc_group_alive(const nx_proc *proc)
{
    nx_proc_group_quiescence state;

    if (proc == NULL) {
        return false;
    }
    state = nx_proc_group_state(proc);
    return state == NX_PROC_GROUP_LIVE || state == NX_PROC_GROUP_UNKNOWN;
}

const char *nx_proc_exit_description(const nx_proc *proc, char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return "";
    }
    if (proc == NULL || !proc->exited) {
        (void)snprintf(buf, cap, "running");
    } else if (proc->signaled) {
        (void)snprintf(buf, cap, "signal %d", proc->signal);
    } else {
        (void)snprintf(buf, cap, "exit %d", proc->code);
    }
    return buf;
}
