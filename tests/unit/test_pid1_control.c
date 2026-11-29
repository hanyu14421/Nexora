#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "nexora/pid1/cgroup.h"
#include "nexora/pid1/shutdown.h"
#include "nexora/pid1/signal.h"

static void nx_test_shutdown_mode_names(void)
{
    nx_pid1_shutdown_mode mode = NX_PID1_SHUTDOWN_HALT;

    NX_CHECK_INT(nx_pid1_shutdown_mode_parse("poweroff", &mode), NX_OK);
    NX_CHECK_INT(mode, NX_PID1_SHUTDOWN_POWEROFF);
    NX_CHECK_STR(nx_pid1_shutdown_mode_name(mode), "poweroff");
    NX_CHECK_INT(nx_pid1_shutdown_mode_parse("reboot", &mode), NX_OK);
    NX_CHECK_STR(nx_pid1_shutdown_mode_name(mode), "reboot");
    NX_CHECK_INT(nx_pid1_shutdown_mode_parse("halt", &mode), NX_OK);
    NX_CHECK_STR(nx_pid1_shutdown_mode_name(mode), "halt");
    NX_CHECK_INT(nx_pid1_shutdown_mode_parse("exit", &mode), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_pid1_shutdown_mode_parse(NULL, &mode), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_STR(nx_pid1_shutdown_mode_name((nx_pid1_shutdown_mode)99), "unknown");
}

static void nx_test_non_pid1_refusals(void)
{
    if (getpid() == 1) {
        return;
    }
    NX_CHECK_INT(nx_pid1_signal_install(), NX_ERR_UNSUPPORTED);
    NX_CHECK_INT(nx_pid1_shutdown_request(NX_PID1_SHUTDOWN_POWEROFF, 1000),
                 NX_ERR_UNSUPPORTED);
    NX_CHECK_INT(nx_pid1_shutdown_converge(0, NULL), NX_ERR_UNSUPPORTED);
    {
        char root[NX_PID1_CGROUP_PATH_MAX];
        char scope[NX_PID1_CGROUP_PATH_MAX];

        NX_CHECK_INT(nx_pid1_cgroup_scope_setup(root, sizeof(root),
                                                scope, sizeof(scope)),
                     NX_ERR_UNSUPPORTED);
    }
}

static void nx_test_forward_validation(void)
{
    nx_pid1_signal_forward forward;

    memset(&forward, 0, sizeof(forward));
    NX_CHECK_INT(nx_pid1_signal_forward_request(NULL), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_ERR_INVALID_ARGUMENT);

    forward.signal_number = SIGUSR1;
    forward.target = NX_PID1_SIGNAL_TARGET_UNKNOWN;
    NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_ERR_INVALID_ARGUMENT);
    forward.target = NX_PID1_SIGNAL_TARGET_SERVICE;
    forward.target_pid = 1;
    NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_ERR_INVALID_ARGUMENT);
    forward.target = NX_PID1_SIGNAL_TARGET_ALL;
    if (getpid() != 1) {
        NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_ERR_UNSUPPORTED);
    }
}

static void nx_test_forward_single_service(void)
{
    nx_pid1_signal_forward forward;
    pid_t child;
    int status;

    if (getpid() == 1) {
        return; /* PID 1 already covers this in the real-environment test */
    }
    child = fork();
    NX_CHECK(child >= 0);
    if (child == 0) {
        (void)raise(SIGSTOP);
        _exit(0);
    }
    /* SIGSTOP is not blockable, so the child is visibly stopped when the
     * forwarded SIGCONT resumes it into a clean exit. */
    (void)waitpid(child, &status, WUNTRACED);
    memset(&forward, 0, sizeof(forward));
    forward.target = NX_PID1_SIGNAL_TARGET_SERVICE;
    forward.target_pid = (int)child;
    forward.signal_number = SIGCONT;
    NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_OK);
    NX_CHECK_INT(waitpid(child, &status, 0), child);
    NX_CHECK(WIFEXITED(status));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_shutdown_mode_names);
    NX_RUN(nx_test_non_pid1_refusals);
    NX_RUN(nx_test_forward_validation);
    NX_RUN(nx_test_forward_single_service);
    NX_TEST_END();
}
