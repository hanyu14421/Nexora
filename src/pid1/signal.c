#define _POSIX_C_SOURCE 200809L

#include "nexora/pid1/signal.h"

#include <errno.h>
#include <signal.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t pending_signal;

static void record_signal(int sig)
{
    pending_signal = sig;
}


int nx_pid1_signal_take(void)
{
    int sig = (int)pending_signal;

    pending_signal = 0;
    return sig;
}

int nx_pid1_signal_peek(void)
{
    return (int)pending_signal;
}

nx_error nx_pid1_signal_install(void)
{
    struct sigaction sa;
    sigset_t blocked;
    int signals[] = {SIGTERM, SIGINT,
#ifdef SIGPWR
                     SIGPWR,
#endif
                     0};

    if (getpid() != 1) {
        return NX_ERR_UNSUPPORTED;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = record_signal;
    sa.sa_flags = SA_RESTART;
    (void)sigemptyset(&sa.sa_mask);
    for (size_t i = 0; signals[i] != 0; i++) {
        if (sigaction(signals[i], &sa, NULL) != 0) {
            return NX_ERR_IO;
        }
    }

    /* Keep SIGCHLD waitable for manager exact-pid ownership. Every other
     * default-action signal must never kill PID 1 by accident. */
    if (sigfillset(&blocked) != 0) {
        return NX_ERR_IO;
    }
    (void)sigdelset(&blocked, SIGCHLD);
    (void)sigdelset(&blocked, SIGTERM);
    (void)sigdelset(&blocked, SIGINT);
#ifdef SIGPWR
    (void)sigdelset(&blocked, SIGPWR);
#endif
    if (sigprocmask(SIG_SETMASK, &blocked, NULL) != 0) {
        return NX_ERR_IO;
    }
    return NX_OK;
}

nx_error nx_pid1_signal_forward_request(const nx_pid1_signal_forward *request)
{
    if (request == NULL || request->signal_number <= 0 ||
        request->signal_number > SIGRTMAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (request->target == NX_PID1_SIGNAL_TARGET_SERVICE) {
        if (request->target_pid <= 1 || request->target_pid == (int)getpid()) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (kill((pid_t)request->target_pid, request->signal_number) != 0) {
            return errno == EPERM || errno == EACCES ? NX_ERR_PERMISSION
                                                     : NX_ERR_IO;
        }
        return NX_OK;
    }
    if (request->target == NX_PID1_SIGNAL_TARGET_ALL) {
        if (getpid() != 1) {
            return NX_ERR_UNSUPPORTED;
        }
        /* Linux excludes PID 1 itself from kill(-1) within this namespace. */
        if (kill(-1, request->signal_number) != 0) {
            return errno == EPERM || errno == EACCES ? NX_ERR_PERMISSION
                                                     : NX_ERR_IO;
        }
        return NX_OK;
    }
    return NX_ERR_INVALID_ARGUMENT;
}
