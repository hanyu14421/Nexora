#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <signal.h>
#include <time.h>
#include <unistd.h>

bool nx_mgr_restart_policy_matches(const nx_unit *unit, int exit_code, int signal)
{
    bool failed = signal != 0 || exit_code != 0;

    if (unit->restart == NX_RESTART_ALWAYS) {
        return true;
    }
    return unit->restart == NX_RESTART_ON_FAILURE && failed;
}

bool nx_mgr_restart_budget_take(const nx_unit *unit, unsigned *count, uint64_t *window_start,
                                uint64_t now)
{
    uint64_t window = (uint64_t)unit->start_limit_interval_sec * 1000u;

    if (window == 0 || *window_start == 0 || now < *window_start ||
        now - *window_start > window) {
        *window_start = now;
        *count = 0;
    }
    (*count)++;
    return unit->start_limit_burst == 0 || *count <= unit->start_limit_burst;
}

static nx_mgr_kill_hook kill_hook = NULL;

void nx_mgr_set_kill_hook(nx_mgr_kill_hook hook)
{
    kill_hook = hook;
}

nx_error nx_mgr_kill_process_group(nx_proc *proc)
{
    if (kill_hook != NULL) {
        return kill_hook(proc, SIGKILL);
    }
    return nx_proc_signal(proc, SIGKILL);
}

static void short_sleep(void)
{
    struct timespec ts = {0, 10L * 1000L * 1000L};

    (void)nanosleep(&ts, NULL);
}

nx_stop_result nx_mgr_stop_process(nx_proc *proc, bool *has_proc, uint64_t deadline,
                                   bool *timeout_hit)
{
    if (timeout_hit != NULL) {
        *timeout_hit = false;
    }
    if (proc == NULL || has_proc == NULL || !*has_proc) {
        return NX_STOP_NO_PROCESS;
    }
    (void)nx_proc_signal(proc, SIGTERM);
    while (nx_mgr_now_ms() < deadline) {
        if (proc->active) {
            (void)nx_proc_poll(proc);
        }
        if (!nx_proc_group_alive(proc)) {
            break;
        }
        short_sleep();
    }
    if (nx_proc_group_alive(proc)) {
        if (timeout_hit != NULL) {
            *timeout_hit = true;
        }
        (void)nx_mgr_kill_process_group(proc);
        deadline = nx_mgr_now_ms() + 2000u;
        while (nx_mgr_now_ms() < deadline && nx_proc_group_alive(proc)) {
            if (proc->active) {
                (void)nx_proc_poll(proc);
            }
            short_sleep();
        }
    }
    if (proc->active) {
        (void)nx_proc_poll(proc);
    }
    if (nx_proc_group_alive(proc) || proc->active) {
        *has_proc = true;
        return NX_STOP_STILL_ALIVE;
    }
    /* Leave the leader zombie in place: the caller still needs the
     * quiescence quality (kernel cgroup vs best-effort /proc fallback) before
     * it reaps and finalizes lifecycle ownership. has_proc stays true on
     * EXITED so a failed reap cannot silently drop ownership. */
    if (proc->exited) {
        return NX_STOP_EXITED;
    }
    *has_proc = false;
    return NX_STOP_NO_PROCESS;
}
