#define _POSIX_C_SOURCE 200809L

#include "runtime-internal.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "nexora/service/process.h"

#define SOCKET_EXEC_TIMEOUT_MS 5000u
#define SOCKET_EXEC_KILL_TIMEOUT_MS 2000u

static uint64_t now_ms(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static nx_error wait_hook(nx_proc *proc, const char *command, unsigned timeout_ms)
{
    uint64_t deadline = now_ms() + timeout_ms;
    bool killed = false;

    while (!nx_proc_poll(proc)) {
        if (!killed && now_ms() >= deadline) {
            (void)nx_proc_signal(proc, SIGKILL);
            killed = true;
            deadline = now_ms() + SOCKET_EXEC_KILL_TIMEOUT_MS;
        } else if (killed && now_ms() >= deadline) {
            return NX_ERR_IO;
        }
        sleep_ms(5);
    }
    nx_proc_reap(proc);
    if (proc->containment != NULL) {
        return NX_ERR_IO;
    }
    if (proc->signaled) {
        (void)fprintf(stderr, "socket exec '%s' killed by signal %d\n", command,
                      proc->signal);
        return NX_ERR_IO;
    }
    if (proc->code != 0) {
        (void)fprintf(stderr, "socket exec '%s' exited with status %d\n", command,
                      proc->code);
        return NX_ERR_IO;
    }
    return NX_OK;
}

static nx_error run_one(const nx_socket_unit *unit, const char *phase, const char *command,
                        unsigned timeout_ms)
{
    nx_proc proc;
    bool ignore = command[0] == '-';
    nx_error err;

    nx_proc_init(&proc);
    err = nx_proc_spawn(ignore ? command + 1 : command, &proc, timeout_ms);
    if (err != NX_OK) {
        (void)fprintf(stderr, "socket %s '%s': %s\n", phase, unit->name,
                      nx_error_name(err));
        return ignore ? NX_OK : err;
    }
    err = wait_hook(&proc, command, timeout_ms);
    return ignore ? NX_OK : err;
}

nx_error nx_runtime_run_socket_exec(nx_runtime *runtime, nx_socket_exec_phase phase)
{
    const char *phase_name = "ExecStartPre";
    size_t i;
    unsigned j;

    if (runtime == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (phase == NX_SOCKET_EXEC_START_POST) {
        phase_name = "ExecStartPost";
    } else if (phase == NX_SOCKET_EXEC_STOP_PRE) {
        phase_name = "ExecStopPre";
    } else if (phase == NX_SOCKET_EXEC_STOP_POST) {
        phase_name = "ExecStopPost";
    }
    for (i = 0; i < runtime->activation.unit_count; i++) {
        const nx_socket_unit *unit = &runtime->activation.units[i];
        unsigned index = (unsigned)phase;
        unsigned timeout_sec =
            (phase == NX_SOCKET_EXEC_START_PRE || phase == NX_SOCKET_EXEC_START_POST)
                ? unit->timeout_start_sec
                : unit->timeout_stop_sec;
        unsigned timeout_ms = timeout_sec == 0 ? SOCKET_EXEC_TIMEOUT_MS : timeout_sec * 1000u;

        for (j = 0; j < unit->exec_command_count[index]; j++) {
            nx_error err = run_one(unit, phase_name, unit->exec_commands[index][j], timeout_ms);

            if (err != NX_OK) {
                (void)snprintf(runtime->last_error, sizeof(runtime->last_error),
                               "%s failed for socket '%s'", phase_name, unit->name);
                return err;
            }
        }
    }
    return NX_OK;
}
