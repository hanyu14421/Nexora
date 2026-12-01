/* L5 scenario: a control client may disappear while its command is running.
 * Killing `nx ctl start` mid-request must not abort the manager job or take the
 * runtime down; the service must still converge to RUNNING.
 */
#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"
#include "scenario_runtime.h"

#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int write_slow(const char *root)
{
    return nx_tmp_write(root, "slow.service",
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'sleep 2'\nTimeoutStartSec=6\n");
}

static int wait_for_running(const char *control, char *out, size_t cap, unsigned tries)
{
    unsigned i;

    for (i = 0; i < tries; i++) {
        if (run_ctl(control, "status slow", out, cap) == 0 &&
            strstr(out, "state=running") != NULL) {
            return 1;
        }
        wait_ms(100);
    }
    return 0;
}

static void test_client_disconnect_keeps_job(void)
{
    char root[256];
    char state[320];
    char control[384];
    char out[2048];
    pid_t runtime = -1;
    pid_t client = -1;
    int status = 0;

    NX_REQUIRE(nx_tmp_make(root, sizeof(root), "scenario-client-gone"));
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_REQUIRE(write_slow(root));
    NX_REQUIRE(mkdir(state, 0700) == 0 || access(state, F_OK) == 0);
    runtime = start_runtime(root, state);
    NX_REQUIRE(runtime > 0);
    if (!wait_for_path(control, 50)) {
        NX_CHECK(false);
        (void)kill(runtime, SIGKILL);
        (void)waitpid(runtime, NULL, 0);
        return;
    }

    client = run_ctl_child(control, "start", "slow");
    NX_REQUIRE(client > 0);
    wait_ms(150);
    NX_CHECK(kill(client, SIGKILL) == 0);
    NX_CHECK(waitpid(client, &status, 0) == client);
    NX_CHECK(WIFSIGNALED(status));

    /* Runtime must still answer and finish the accepted start. */
    NX_CHECK_INT(run_ctl(control, "ping", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "OK pong") != NULL);
    NX_CHECK(wait_for_running(control, out, sizeof(out), 50));
    NX_CHECK_INT(run_ctl(control, "stop slow", out, sizeof(out)), 0);
    NX_CHECK_INT(run_ctl(control, "shutdown poweroff", out, sizeof(out)), 0);
    NX_CHECK(stop_runtime(runtime));
    NX_CHECK(access(control, F_OK) != 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_client_disconnect_keeps_job);
    NX_TEST_END();
}
