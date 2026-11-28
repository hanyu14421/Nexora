#define _POSIX_C_SOURCE 200809L

#include "process_internal.h"

#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NX_ABORT_REAP_STEPS 250u

static nx_proc_kill_fn abort_group_kill;
static nx_proc_kill_fn abort_child_kill;
static nx_proc_waitpid_fn abort_waitpid;

void nx_proc_destroy_or_retain(pid_t pid, struct nx_proc_containment *containment)
{
    if (containment == NULL) {
        return;
    }
    if (nx_proc_containment_destroy(containment) != NX_OK) {
        nx_proc_containment_retain(containment, pid);
    }
}

void nx_proc_set_spawn_abort_kill_hooks(nx_proc_kill_fn group_kill,
                                        nx_proc_kill_fn child_kill)
{
    abort_group_kill = group_kill;
    abort_child_kill = child_kill;
}

void nx_proc_set_spawn_abort_wait_hook(nx_proc_waitpid_fn wait_fn)
{
    abort_waitpid = wait_fn;
}

static int abort_kill_group(pid_t pid)
{
    int r;

    do {
        r = abort_group_kill != NULL ? abort_group_kill(pid, SIGKILL)
                                     : kill(-pid, SIGKILL);
    } while (r < 0 && errno == EINTR);
    return r;
}

static int abort_kill_child(pid_t pid)
{
    int r;

    do {
        r = abort_child_kill != NULL ? abort_child_kill(pid, SIGKILL)
                                     : kill(pid, SIGKILL);
    } while (r < 0 && errno == EINTR);
    return r;
}

static void abort_sleep_ms(unsigned ms)
{
    struct timespec ts = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L};

    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

/* SIGKILL is asynchronous. A leader in uninterruptible sleep may not become
 * reapable immediately, so this waits a bounded interval instead of the old
 * unbounded waitpid(..., 0). When the deadline expires the manager keeps a
 * pending record and retries from its poll loop. */
static bool abort_reap_bounded(pid_t pid, int *status)
{
    for (unsigned i = 0; i < NX_ABORT_REAP_STEPS; i++) {
        pid_t r;
        do {
            r = abort_waitpid != NULL ? abort_waitpid(pid, status, WNOHANG)
                                      : waitpid(pid, status, WNOHANG);
        } while (r < 0 && errno == EINTR);
        if (r == pid || (r < 0 && errno == ECHILD)) {
            return true;
        }
        if (r < 0) {
            return false;
        }
        abort_sleep_ms(1u);
    }
    return false;
}

static bool abort_retain(pid_t pid, struct nx_proc_containment *containment)
{
    if (containment != NULL) {
        nx_proc_containment_retain(containment, pid);
        return true;
    }
    return nx_proc_pending_child_retain(pid) == NX_OK;
}

nx_error nx_proc_abort_spawn_child(pid_t pid, struct nx_proc_containment *containment)
{
    nx_error result = NX_OK;
    bool delivered = false;

    if (pid <= 0) {
        nx_proc_destroy_or_retain(0, containment);
        return NX_OK;
    }
    if (containment != NULL &&
        nx_proc_containment_kill(containment) != NX_OK) {
        /* The containment kill is not the only termination route. Classify it,
         * then still terminate the process group and retain cleanup if the
         * subtree cannot be removed. */
        result = NX_ERR_IO;
    }
    if (abort_kill_group(pid) == 0) {
        delivered = true;
    } else {
        int group_errno = errno;
        /* While the PID is our unreaped child, a direct signal cannot hit a
         * recycled process. The group error still matters: if the group exists
         * but cannot be signaled, retain it for a later retry. */
        if (abort_kill_child(pid) == 0) {
            delivered = true;
        } else if (group_errno == ESRCH && errno == ESRCH) {
            delivered = true;
        } else {
            result = NX_ERR_IO;
        }
    }

    if (!delivered || !abort_reap_bounded(pid, &(int){0})) {
        result = NX_ERR_IO;
        if (!abort_retain(pid, containment)) {
            result = NX_ERR_IO;
        }
        /* If we did not own the containment through a pending record, the
         * caller still holds it; never free it here without confirmed reap. */
        return result;
    }
    if (containment != NULL) {
        if (nx_proc_containment_destroy(containment) != NX_OK) {
            nx_proc_containment_retain(containment, 0);
            result = NX_ERR_IO;
        }
    }
    return result;
}
