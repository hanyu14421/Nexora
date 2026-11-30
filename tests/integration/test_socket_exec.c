#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

static int write_units(const char *root, bool failing)
{
    char socket_body[2048];
    char script[512];
    char pre[320];
    char post[320];
    char stoppre[320];
    char stoppost[320];

    if (!nx_tmp_write(root, "app.service",
                      "[Service]\nType=simple\nExecStart=/bin/true\n")) {
        return 0;
    }
    (void)snprintf(pre, sizeof(pre), "%s/pre", root);
    (void)snprintf(post, sizeof(post), "%s/post", root);
    (void)snprintf(stoppre, sizeof(stoppre), "%s/stoppre", root);
    (void)snprintf(stoppost, sizeof(stoppost), "%s/stoppost", root);
    (void)snprintf(script, sizeof(script),
                   "/bin/sh -c 'printf x > %s'", pre);
    (void)snprintf(socket_body, sizeof(socket_body),
                   "[Socket]\nListenStream=%s/app.sock\nService=app\n"
                   "ExecStartPre=%s\nExecStartPost=/bin/sh -c 'printf x > %s'\n"
                   "ExecStopPre=/bin/sh -c 'printf x > %s'\n"
                   "ExecStopPost=/bin/sh -c 'printf x > %s'\n",
                   root, failing ? "/bin/false" : script, post, stoppre, stoppost);
    return nx_tmp_write(root, "app.socket", socket_body);
}

static bool marker(const char *root, const char *name)
{
    char path[384];

    (void)snprintf(path, sizeof(path), "%s/%s", root, name);
    return access(path, F_OK) == 0;
}

static nx_error start_runtime(nx_runtime *runtime, const char *root, const char *state,
                              const char *control)
{
    nx_runtime_init(runtime);
    {
        nx_error err = nx_runtime_load(runtime, root, state, "none", control);
        if (err != NX_OK) {
            return err;
        }
    }
    return nx_runtime_start(runtime);
}

static void nx_test_socket_exec_order(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "sockexec")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_REQUIRE(write_units(root, false));
    {
        nx_error err = start_runtime(&runtime, root, state, control);

        if (err != NX_OK) {
            (void)fprintf(stderr, "start error %d: %s\n", err, runtime.last_error);
        }
        NX_CHECK_INT(err, NX_OK);
    }
    NX_CHECK(marker(root, "pre"));
    NX_CHECK(marker(root, "post"));
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    NX_CHECK(marker(root, "stoppre"));
    NX_CHECK(marker(root, "stoppost"));
    nx_runtime_close(&runtime);
}

static void nx_test_socket_exec_start_failure(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "sockexec-fail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_REQUIRE(write_units(root, true));
    NX_CHECK_INT(start_runtime(&runtime, root, state, control), NX_ERR_IO);
    NX_CHECK(!marker(root, "post"));
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_socket_exec_order);
    NX_RUN(nx_test_socket_exec_start_failure);
    NX_TEST_END();
}
