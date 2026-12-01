/* L5 failure-path scenario: when a required dependency fails to spawn, the
 * dependent service must never start and the runtime must remain healthy.
 * This crosses IPC, Manager, dependency activation and real process spawn.
 */
#define _POSIX_C_SOURCE 200809L

#include "scenario_runtime.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int write_root(const char *root)
{
    char body[1200];

    (void)snprintf(body, sizeof(body),
                   "[Unit]\nRequires=dep\n[Lifecycle]\nKind=process\nReady=exec\n"
                   "[Service]\nExecStart=/bin/sh -c 'echo $$ > %s/root.pid; exec /bin/sleep 30'\n"
                   "TimeoutStopSec=2\n",
                   root);
    return nx_tmp_write(root, "root.service", body);
}

static int write_failing_dep(const char *root)
{
    return nx_tmp_write(root, "dep.service",
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'exit 1'\nTimeoutStartSec=2\n");
}

static void test_dependency_failure_blocks_start(void)
{
    char root[256];
    char state[320];
    char control[384];
    char root_pid_file[384];
    char out[2048];
    pid_t runtime = -1;
    pid_t tracked[1] = {0};

    if (!nx_tmp_make(root, sizeof(root), "scenario-start-fail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(root_pid_file, sizeof(root_pid_file), "%s/root.pid", root);
    NX_REQUIRE(write_failing_dep(root));
    NX_REQUIRE(write_root(root));
    NX_REQUIRE(mkdir(state, 0700) == 0 || access(state, F_OK) == 0);
    runtime = start_runtime(root, state);
    NX_REQUIRE(runtime > 0);

    if (!wait_for_path(control, 50)) {
        NX_CHECK(false);
        goto cleanup;
    }
    /* The CLI follows the asynchronous job and must report failure. */
    {
        struct timespec before;
        struct timespec after;
        int start_rc;
        long elapsed_ms;

        (void)clock_gettime(CLOCK_MONOTONIC, &before);
        start_rc = run_ctl(control, "start root", out, sizeof(out));
        (void)clock_gettime(CLOCK_MONOTONIC, &after);
        elapsed_ms = (after.tv_sec - before.tv_sec) * 1000L +
                     (after.tv_nsec - before.tv_nsec) / 1000000L;
        NX_CHECK_INT(start_rc, 1);
        NX_CHECK(strstr(out, "unit stopped before reaching running") != NULL);
        NX_CHECK(elapsed_ms < 5000);
    }
    wait_ms(200);
    NX_CHECK(access(root_pid_file, F_OK) != 0);
    if (run_ctl(control, "status root", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "state=running") == NULL);
    if (run_ctl(control, "status dep", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "state=failed") != NULL ||
             strstr(out, "state=stopped") != NULL);
    if (run_ctl(control, "ping", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "OK pong") != NULL);
    if (run_ctl(control, "shutdown poweroff", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK_INT(stop_runtime(runtime), SCENARIO_RUNTIME_OK);
    runtime = -1;
    NX_CHECK(access(control, F_OK) != 0);

cleanup:
    scenario_cleanup(runtime, control, root, tracked, 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_dependency_failure_blocks_start);
    NX_TEST_END();
}
