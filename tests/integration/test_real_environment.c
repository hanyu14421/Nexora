#define _POSIX_C_SOURCE 200809L

/* Behaviour test against the real machine, not a fixture tree.
 *
 * This runs unchanged on a normal Linux host, on a container, and in CI. It
 * asserts invariants that must hold everywhere; when NX_EXPECTED_ENV is set
 * ("container") it additionally asserts that container execution is detected.
 * CI runs it twice: on the runner (host style) and inside a container job. */
#include "nexora/environment/detect.h"
#include "nexora/pid1/bootstrap.h"
#include "nexora/pid1/environment.h"
#include "nexora/pid1/reaper.h"
#include "nexora/pid1/shutdown.h"
#include "nexora/pid1/signal.h"
#include "harness.h"

#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void nx_test_detect_succeeds(void)
{
    nx_environment env;

    NX_CHECK_INT(nx_environment_detect(&env, NULL), NX_OK);
    NX_CHECK(env.host.status != NX_STATUS_ERROR);
    NX_CHECK(env.container.status != NX_STATUS_ERROR);
}

static void nx_test_top_level_consistency(void)
{
    nx_environment env;

    NX_CHECK_INT(nx_environment_detect(&env, NULL), NX_OK);
    if (env.container.status == NX_STATUS_DETECTED) {
        NX_CHECK_INT(env.host.environment, NX_EXECUTION_CONTAINER);
    }
    if (env.host.environment == NX_EXECUTION_HOST) {
        NX_CHECK_INT(env.container.status, NX_STATUS_NOT_DETECTED);
        NX_CHECK_INT(env.container.type, NX_CONTAINER_NONE);
    }
    if (env.host.environment == NX_EXECUTION_CONTAINER) {
        NX_CHECK_INT(env.container.status, NX_STATUS_DETECTED);
    }
    if (env.nesting.nested) {
        NX_CHECK_INT(env.container.status, NX_STATUS_DETECTED);
    }
    printf("  observed: environment=%s container=%s type=%s runtime=%s\n",
           nx_execution_environment_name(env.host.environment),
           nx_status_name(env.container.status), nx_container_type_name(env.container.type),
           nx_container_runtime_name(env.runtime.runtime));
}

static void nx_test_auxiliary_information(void)
{
    nx_environment env;

    NX_CHECK_INT(nx_environment_detect(&env, NULL), NX_OK);
    NX_CHECK(env.architecture.bits == 32u || env.architecture.bits == 64u);
    NX_CHECK_INT(env.kernel.status, NX_STATUS_DETECTED);
    NX_CHECK(strlen(env.kernel.release) > 0);
    NX_CHECK(env.libc.type != NX_LIBC_UNKNOWN || env.libc.status == NX_STATUS_UNKNOWN);
    NX_CHECK(env.capabilities.status != NX_STATUS_ERROR);
    NX_CHECK(env.distro.status == NX_STATUS_DETECTED || env.distro.status == NX_STATUS_UNKNOWN);
    if (env.distro.status == NX_STATUS_DETECTED) {
        NX_CHECK(strlen(env.distro.id) > 0);
        printf("  distro=%s %s libc=%s(%s) kernel=%s arch=%s\n", env.distro.id,
               env.distro.version_id, nx_libc_type_name(env.libc.type), env.libc.version,
               env.kernel.release, nx_architecture_name(env.architecture.arch));
    }
}

static void nx_test_pid1_identity(void)
{
    nx_environment env;
    nx_pid1_identity identity;

    NX_CHECK_INT(nx_environment_detect(&env, NULL), NX_OK);
    NX_CHECK_INT(nx_pid1_identity_detect(NULL, &env, &identity), NX_OK);
    if (!identity.is_pid1) {
        NX_CHECK_INT(identity.scope, NX_PID_SCOPE_NOT_PID1);
        NX_CHECK_INT(identity.status, NX_STATUS_DETECTED);
    }
    if (identity.scope == NX_PID_SCOPE_HOST_INIT) {
        NX_CHECK_INT(env.namespaces.self_nspid_depth, 1);
    }
    if (identity.scope == NX_PID_SCOPE_NAMESPACE_INIT) {
        NX_CHECK(!identity.host_pid1_observable);
    }
    printf("  pid1: pid=%d is_pid1=%s scope=%s host_pid1_observable=%s\n", identity.pid,
           identity.is_pid1 ? "yes" : "no", nx_pid_scope_name(identity.scope),
           identity.host_pid1_observable ? "yes" : "no");
}

static bool nx_test_owned_pid(pid_t pid, void *ctx)
{
    return pid == *(pid_t *)ctx;
}

static bool nx_test_owned_none(pid_t pid, void *ctx)
{
    (void)pid;
    (void)ctx;
    return false;
}

static void nx_test_pid1_reaper(void)
{
    pid_t managed;
    pid_t orphan;
    int status;
    size_t reaped = 0;
    size_t total = 0;
    struct timespec tick = {0, 1000000};

    if (getpid() != 1) {
        return;
    }
    managed = fork();
    NX_CHECK(managed >= 0);
    if (managed == 0) {
        _exit(7);
    }
    orphan = fork();
    NX_CHECK(orphan >= 0);
    if (orphan == 0) {
        _exit(0);
    }
    /* waitid(WNOWAIT) reports the lower-pid managed zombie first; the orphan
     * behind it must still be reaped without stealing the manager's status. */
    NX_CHECK_INT(nx_pid1_reaper_start(nx_test_owned_pid, &managed), NX_OK);
    for (unsigned i = 0; i < 100 && total == 0; i++) {
        reaped = 0;
        NX_CHECK_INT(nx_pid1_reap_orphans(&reaped), NX_OK);
        total += reaped;
        if (total == 0) {
            (void)nanosleep(&tick, NULL);
        }
    }
    NX_CHECK(total == 1);
    NX_CHECK(waitpid(orphan, &status, WNOHANG) == -1);
    NX_CHECK_INT(waitpid(managed, &status, 0), managed);
    NX_CHECK(WIFEXITED(status));

    NX_CHECK_INT(nx_pid1_reaper_start(nx_test_owned_none, NULL), NX_OK);
    reaped = 0;
    NX_CHECK_INT(nx_pid1_reap_orphans(&reaped), NX_OK);
    NX_CHECK(reaped == 0);
}

static void nx_test_pid1_signal_forwarding(void)
{
    nx_pid1_signal_forward forward;
    pid_t child;
    int status;
    sigset_t empty;

    if (getpid() != 1) {
        return;
    }
    child = fork();
    NX_CHECK(child >= 0);
    if (child == 0) {
        (void)sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        (void)sleep(30);
        _exit(0);
    }
    memset(&forward, 0, sizeof(forward));
    forward.target = NX_PID1_SIGNAL_TARGET_SERVICE;
    forward.target_pid = (int)child;
    forward.signal_number = SIGUSR1;
    NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_OK);
    NX_CHECK_INT(waitpid(child, &status, 0), child);
    NX_CHECK(WIFSIGNALED(status));
    NX_CHECK_INT(WTERMSIG(status), SIGUSR1);

    forward.target_pid = 1;
    NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_ERR_INVALID_ARGUMENT);
}

static void nx_test_pid1_shutdown_convergence(void)
{
    pid_t child;
    int status;
    size_t reaped = 0;
    sigset_t empty;

    if (getpid() != 1) {
        return;
    }
    child = fork();
    NX_CHECK(child >= 0);
    if (child == 0) {
        (void)sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        for (;;) {
            (void)pause();
        }
    }
    NX_CHECK_INT(nx_pid1_shutdown_converge(200, &reaped), NX_OK);
    NX_CHECK(reaped >= 1);
    (void)status;
}

static void nx_test_reserved_pid1_apis(void)
{
    nx_pid1_bootstrap_config config;
    nx_pid1_stage stage = NX_PID1_STAGE_NONE;
    nx_pid1_signal_forward forward;
    nx_pid1_shutdown_mode mode = NX_PID1_SHUTDOWN_POWEROFF;
    size_t reaped = 12345;

    memset(&config, 0, sizeof(config));
    memset(&forward, 0, sizeof(forward));
    if (getpid() == 1) {
        /* Running as PID 1 must execute the early stage; skip mounts here so
         * the probe never changes the container's mount namespace. */
        config.skip_early_mounts = true;
        NX_CHECK_INT(nx_pid1_bootstrap(&config, &stage), NX_OK);
        NX_CHECK_INT(stage, NX_PID1_STAGE_EARLY);
    } else {
        NX_CHECK_INT(nx_pid1_bootstrap(&config, &stage), NX_ERR_UNSUPPORTED);
        NX_CHECK_INT(stage, NX_PID1_STAGE_NONE);
    }
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_EARLY, NX_PID1_STAGE_RUNNING),
                 NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_ERR_INVALID_ARGUMENT);
    if (getpid() == 1) {
        NX_CHECK_INT(nx_pid1_signal_install(), NX_OK);
        NX_CHECK_INT(nx_pid1_signal_install(), NX_OK);
        NX_CHECK_INT(nx_pid1_signal_take(), 0);
        NX_CHECK_INT(nx_pid1_signal_forward_request(&forward), NX_ERR_INVALID_ARGUMENT);
    } else {
        NX_CHECK_INT(nx_pid1_signal_install(), NX_ERR_UNSUPPORTED);
        NX_CHECK_INT(nx_pid1_reaper_start(NULL, NULL), NX_ERR_UNSUPPORTED);
        NX_CHECK_INT(nx_pid1_reap_orphans(&reaped), NX_ERR_UNSUPPORTED);
        NX_CHECK(reaped == 12345);
        /* Never invoke the machine action outside PID 1: it is refused by
         * design, and with PID 1 present it would really power off the test. */
        NX_CHECK_INT(nx_pid1_shutdown_request(mode, 1000), NX_ERR_UNSUPPORTED);
    }
}

static void nx_test_expected_environment(void)
{
    const char *expected = getenv("NX_EXPECTED_ENV");
    nx_environment env;

    if (expected == NULL) {
        return;
    }
    NX_CHECK_INT(nx_environment_detect(&env, NULL), NX_OK);
    if (strcmp(expected, "container") == 0) {
        NX_CHECK_INT(env.host.environment, NX_EXECUTION_CONTAINER);
        NX_CHECK_INT(env.container.status, NX_STATUS_DETECTED);
    } else if (strcmp(expected, "host") == 0) {
        NX_CHECK_INT(env.host.environment, NX_EXECUTION_HOST);
    } else {
        NX_CHECK(0);
    }
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_detect_succeeds);
    NX_RUN(nx_test_top_level_consistency);
    NX_RUN(nx_test_auxiliary_information);
    NX_RUN(nx_test_pid1_identity);
    NX_RUN(nx_test_pid1_reaper);
    NX_RUN(nx_test_pid1_signal_forwarding);
    NX_RUN(nx_test_pid1_shutdown_convergence);
    NX_RUN(nx_test_reserved_pid1_apis);
    NX_RUN(nx_test_expected_environment);
    NX_TEST_END();
}
