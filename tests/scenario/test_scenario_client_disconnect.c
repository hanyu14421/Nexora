/* L5 scenario: a control client may disappear while its command is running.
 * Killing `nx ctl start` only after the service marker appears proves the
 * runtime has accepted the request and entered the real execution phase.
 * The manager job must still converge to RUNNING and the runtime must stay up.
 */
#define _POSIX_C_SOURCE 200809L

#include "scenario_runtime.h"
#include "tempdir.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int write_slow(const char *root)
{
    char body[1200];

    (void)snprintf(body, sizeof(body),
                   "[Lifecycle]\nKind=scripted\n[Service]\n"
                   "ExecStart=/bin/sh -c 'echo started > %s/started.marker; sleep 2'\n"
                   "TimeoutStartSec=6\n",
                   root);
    return nx_tmp_write(root, "slow.service", body);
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
    char marker[384];
    char out[2048];
    pid_t runtime = -1;
    pid_t client = -1;
    pid_t tracked[1];
    int status = 0;

    if (!nx_tmp_make(root, sizeof(root), "scenario-client-gone")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(marker, sizeof(marker), "%s/started.marker", root);
    NX_REQUIRE(write_slow(root));
    NX_REQUIRE(mkdir(state, 0700) == 0 || access(state, F_OK) == 0);
    runtime = start_runtime(root, state);
    NX_REQUIRE(runtime > 0);

    if (!wait_for_path(control, 50)) {
        NX_CHECK(false);
        goto cleanup;
    }
    client = run_ctl_child(control, "start", "slow");
    if (client <= 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (!wait_for_path(marker, 30)) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(kill(client, SIGKILL) == 0);
    NX_CHECK(waitpid(client, &status, 0) == client);
    NX_CHECK(WIFSIGNALED(status));
    client = -1;

    /* Runtime must still answer and finish the accepted start. */
    if (run_ctl(control, "ping", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "OK pong") != NULL);
    NX_CHECK(wait_for_running(control, out, sizeof(out), 50));
    if (run_ctl(control, "stop slow", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (run_ctl(control, "shutdown poweroff", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK_INT(stop_runtime(runtime), SCENARIO_RUNTIME_OK);
    runtime = -1;
    NX_CHECK(access(control, F_OK) != 0);

cleanup:
    tracked[0] = client;
    scenario_cleanup(runtime, control, root, tracked, 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_client_disconnect_keeps_job);
    NX_TEST_END();
}
