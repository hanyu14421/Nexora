/* Shared runtime/CLI helpers for L5 scenario tests. */
#ifndef NX_SCENARIO_RUNTIME_H
#define NX_SCENARIO_RUNTIME_H

#define _POSIX_C_SOURCE 200809L
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "harness.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef NX_CLI
#define NX_CLI "nx"
#endif
#ifndef NX_RUNTIME
#define NX_RUNTIME "nx-runtime"
#endif

#define SCENARIO_RUNTIME_OK 0
#define SCENARIO_RUNTIME_STATUS 1
#define SCENARIO_RUNTIME_REAPED_ELSEWHERE 2
#define SCENARIO_RUNTIME_FORCED 3
#define SCENARIO_RUNTIME_WAIT_ERROR 4
#define SCENARIO_CTL_WAIT_ERROR (-1)
#define SCENARIO_CTL_SIGNALED (-2)
#define SCENARIO_CTL_OTHER (-3)
#define SCENARIO_CTL_TIMEOUT (-5)
#define SCENARIO_CTL_TIMEOUT_MS 15000u

static inline void wait_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static inline pid_t start_runtime(const char *root, const char *state)
{
    pid_t pid = fork();

    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        char unit_arg[320];
        char state_arg[384];

        (void)snprintf(unit_arg, sizeof(unit_arg), "--unit-dir=%s", root);
        (void)snprintf(state_arg, sizeof(state_arg), "--state-dir=%s", state);
        execl(NX_RUNTIME, "nx-runtime", unit_arg, state_arg, (char *)NULL);
        _exit(127);
    }
    return pid;
}

/* Run one `nx ctl` command with a bounded wait. A hung IPC peer must not hang
 * the CTest process forever, so the child is killed and reported separately. */
static inline int run_ctl(const char *control, const char *extra, char *out, size_t cap)
{
    char command[1024];
    char path[256];
    pid_t pid;
    FILE *f;
    int status = 0;
    int reaped = 0;
    unsigned i;
    size_t n = 0;

    out[0] = '\0';
    (void)snprintf(path, sizeof(path), "/tmp/nx-scenario-ctl-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command), "exec %s ctl --control=%s %s", NX_CLI,
                   control, extra);
    pid = fork();
    if (pid < 0) {
        return SCENARIO_CTL_WAIT_ERROR;
    }
    if (pid == 0) {
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

        if (fd >= 0) {
            (void)dup2(fd, STDOUT_FILENO);
            (void)dup2(fd, STDERR_FILENO);
            (void)close(fd);
        }
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    for (i = 0; i < SCENARIO_CTL_TIMEOUT_MS / 100u; i++) {
        pid_t r = waitpid(pid, &status, WNOHANG);

        if (r == pid) {
            reaped = 1;
            break;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r < 0) {
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, &status, 0);
            (void)remove(path);
            return SCENARIO_CTL_WAIT_ERROR;
        }
        wait_ms(100);
    }
    if (!reaped) {
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        (void)remove(path);
        return SCENARIO_CTL_TIMEOUT;
    }
    f = fopen(path, "r");
    if (f != NULL) {
        n = fread(out, 1, cap - 1u, f);
        (void)fclose(f);
    }
    out[n] = '\0';
    (void)remove(path);
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return WIFSIGNALED(status) ? SCENARIO_CTL_SIGNALED : SCENARIO_CTL_OTHER;
}

static inline pid_t run_ctl_child(const char *control, const char *verb, const char *unit)
{
    pid_t pid = fork();

    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        char control_arg[384];

        (void)snprintf(control_arg, sizeof(control_arg), "--control=%s", control);
        execl(NX_CLI, "nx", "ctl", control_arg, verb, unit, (char *)NULL);
        _exit(127);
    }
    return pid;
}

/* Reap the runtime, distinguishing a normal exit from a signal, an already
 * reaped child, an unexpected wait error and a forced timeout cleanup. */
static inline int stop_runtime(pid_t pid)
{
    int status = 0;
    unsigned i;

    if (pid <= 0) {
        return SCENARIO_RUNTIME_REAPED_ELSEWHERE;
    }
    for (i = 0; i < 50; i++) {
        pid_t r = waitpid(pid, &status, WNOHANG);

        if (r == pid) {
            return WIFEXITED(status) && WEXITSTATUS(status) == 0
                       ? SCENARIO_RUNTIME_OK
                       : SCENARIO_RUNTIME_STATUS;
        }
        if (r < 0 && errno == EINTR) {
            continue;
        }
        if (r < 0 && errno == ECHILD) {
            return SCENARIO_RUNTIME_REAPED_ELSEWHERE;
        }
        if (r < 0) {
            return SCENARIO_RUNTIME_WAIT_ERROR;
        }
        wait_ms(100);
    }
    (void)kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return SCENARIO_RUNTIME_FORCED;
}

static inline int scenario_shutdown(pid_t runtime, const char *control)
{
    char out[512];

    if (runtime <= 0) {
        return SCENARIO_RUNTIME_REAPED_ELSEWHERE;
    }
    if (control != NULL && access(control, F_OK) == 0) {
        (void)run_ctl(control, "shutdown poweroff", out, sizeof(out));
    }
    return stop_runtime(runtime);
}

static inline int scenario_rm_entry(const char *path, const struct stat *st, int flag,
                                    struct FTW *ftw)
{
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static inline void scenario_rmtree(const char *dir)
{
    if (dir != NULL && dir[0] != '\0') {
        (void)nftw(dir, scenario_rm_entry, 16, FTW_DEPTH | FTW_PHYS);
    }
}

/* Every failure after the runtime starts goes here: best-effort orderly
 * shutdown, then kill any tracked service/client PIDs, then remove the tree. */
static inline void scenario_cleanup(pid_t runtime, const char *control, const char *dir,
                                    pid_t *pids, size_t count)
{
    size_t i;

    if (runtime > 0) {
        (void)scenario_shutdown(runtime, control);
    }
    for (i = 0; i < count; i++) {
        if (pids[i] > 1 && kill(pids[i], 0) == 0) {
            (void)kill(pids[i], SIGKILL);
        }
    }
    scenario_rmtree(dir);
}

static inline int wait_for_path(const char *path, unsigned tries)
{
    unsigned i;

    for (i = 0; i < tries; i++) {
        if (access(path, F_OK) == 0) {
            return 1;
        }
        wait_ms(100);
    }
    return 0;
}

static inline int wait_for_pid_change(const char *path, pid_t old, pid_t *out, unsigned tries)
{
    unsigned i;

    for (i = 0; i < tries; i++) {
        FILE *f = fopen(path, "r");
        long value = 0;

        if (f != NULL) {
            if (fscanf(f, "%ld", &value) == 1) {
                (void)fclose(f);
                if (value > 0 && (pid_t)value != old) {
                    *out = (pid_t)value;
                    return 1;
                }
            } else {
                (void)fclose(f);
            }
        }
        wait_ms(100);
    }
    return 0;
}

static inline int wait_for_gone(pid_t pid, unsigned tries)
{
    unsigned i;

    if (pid <= 0) {
        return 1;
    }
    for (i = 0; i < tries; i++) {
        if (kill(pid, 0) != 0) {
            return 1;
        }
        wait_ms(100);
    }
    return kill(pid, 0) != 0;
}

static inline int read_pid(const char *path, pid_t *out)
{
    FILE *f = fopen(path, "r");
    long value = 0;
    int ok;

    if (f == NULL) {
        return 0;
    }
    ok = fscanf(f, "%ld", &value) == 1 && value > 0;
    (void)fclose(f);
    if (ok) {
        *out = (pid_t)value;
    }
    return ok;
}

#endif
