#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

static int write_service(const char *root)
{
    return nx_tmp_write(root, "app.service",
                        "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                        "TimeoutStopSec=2\n");
}

static int write_socket(const char *root)
{
    char body[512];

    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/app.sock\nService=app\n", root);
    return nx_tmp_write(root, "app.socket", body);
}

static int write_simple_timer(const char *root)
{
    return nx_tmp_write(root, "app.timer",
                        "[Timer]\nOnActiveSec=2s\nAccuracySec=0\nUnit=app.service\n");
}

static int write_persistent_timer(const char *root)
{
    return nx_tmp_write(root, "persistent.timer",
                        "[Timer]\nOnCalendar=hourly\nPersistent=yes\nUnit=app.service\n");
}

static int make_state_dir(const char *state)
{
    return mkdir(state, 0700) == 0;
}

static void nx_test_ipc_conflict_rolls_back_and_retries(void)
{
    char root[256];
    char state[320];
    char control[384];
    char bad[384];
    nx_runtime runtime;
    nx_error err;
    FILE *f;

    if (!nx_tmp_make(root, sizeof(root), "rt-rollback-ipc")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(bad, sizeof(bad), "%s", control);
    NX_CHECK(write_service(root));
    NX_CHECK(write_socket(root));
    NX_CHECK(write_simple_timer(root));
    NX_CHECK(make_state_dir(state));
    f = fopen(bad, "w");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        (void)fputs("not a socket\n", f);
        (void)fclose(f);
    }

    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    err = nx_runtime_start(&runtime);
    NX_CHECK(err != NX_OK);
    NX_CHECK(strstr(nx_runtime_error(&runtime), "control socket start") != NULL);
    NX_CHECK(runtime.started == false);
    NX_CHECK(runtime.activation.prepared == false);
    NX_CHECK_INT(runtime.activation.socket_count, 0);
    NX_CHECK(runtime.timers.started == false);
    NX_CHECK(runtime.ipc.started == false);

    /* Remove the conflicting file and retry the same runtime object. */
    NX_CHECK(unlink(bad) == 0);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK(runtime.started == true);
    NX_CHECK(runtime.activation.prepared == true);
    NX_CHECK(runtime.activation.socket_count > 0);
    NX_CHECK(runtime.timers.started == true);
    NX_CHECK(runtime.ipc.started == true);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_timer_failure_rolls_back_and_retries(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "rt-rollback-timer")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(write_service(root));
    NX_CHECK(write_socket(root));
    NX_CHECK(write_persistent_timer(root));

    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, NULL, "none", control);
    NX_CHECK_INT(err, NX_OK);
    err = nx_runtime_start(&runtime);
    NX_CHECK(err != NX_OK);
    NX_CHECK(strstr(nx_runtime_error(&runtime), "timer start") != NULL);
    NX_CHECK(strstr(nx_runtime_error(&runtime), "state directory") != NULL);
    NX_CHECK(runtime.started == false);
    NX_CHECK(runtime.activation.prepared == false);
    NX_CHECK_INT(runtime.activation.socket_count, 0);
    NX_CHECK(runtime.timers.started == false);
    NX_CHECK(runtime.ipc.started == false);

    /* Supply the missing state directory, then retry on the same object. */
    NX_CHECK(make_state_dir(state));
    (void)snprintf(runtime.state_dir, sizeof(runtime.state_dir), "%s", state);
    nx_timers_set_state_dir(&runtime.timers, state);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK(runtime.started == true);
    NX_CHECK(runtime.activation.prepared == true);
    NX_CHECK(runtime.timers.started == true);
    NX_CHECK(runtime.ipc.started == true);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}


static void nx_test_stop_releases_runtime_resources(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "rt-stop")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(write_service(root));
    NX_CHECK(write_socket(root));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK(runtime.activation.prepared == true);
    NX_CHECK(runtime.timers.started == true);
    NX_CHECK(runtime.ipc.started == true);

    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    NX_CHECK(runtime.started == false);
    NX_CHECK(runtime.activation.prepared == false);
    NX_CHECK_INT(runtime.activation.socket_count, 0);
    NX_CHECK(runtime.timers.started == false);
    NX_CHECK(runtime.ipc.started == false);

    /* stop is not terminal: the same object can start again. */
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK(runtime.started == true);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_ipc_conflict_rolls_back_and_retries);
    NX_RUN(nx_test_timer_failure_rolls_back_and_retries);
    NX_RUN(nx_test_stop_releases_runtime_resources);
    NX_TEST_END();
}
