/* Shared runtime/CLI helpers for L5 scenario tests. */
#ifndef NX_SCENARIO_RUNTIME_H
#define NX_SCENARIO_RUNTIME_H

#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef NX_CLI
#define NX_CLI "nx"
#endif
#ifndef NX_RUNTIME
#define NX_RUNTIME "nx-runtime"
#endif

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

static inline int run_ctl(const char *control, const char *extra, char *out, size_t cap)
{
    char command[1024];
    char path[256];
    FILE *f;
    int status;
    size_t n = 0;

    (void)snprintf(path, sizeof(path), "/tmp/nx-scenario-ctl-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command), "%s ctl --control=%s %s > %s 2>&1", NX_CLI,
                   control, extra, path);
    status = system(command);
    f = fopen(path, "r");
    if (f != NULL) {
        n = fread(out, 1, cap - 1u, f);
        (void)fclose(f);
    }
    out[n] = '\0';
    (void)remove(path);
    if (status == -1) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -2;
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

static inline void wait_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static inline int stop_runtime(pid_t pid)
{
    int status = 0;
    unsigned i;

    for (i = 0; i < 50; i++) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid || (r < 0 && access("/proc", F_OK) != 0)) {
            return WIFEXITED(status) && WEXITSTATUS(status) == 0;
        }
        wait_ms(100);
    }
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, &status, 0);
    return 0;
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
