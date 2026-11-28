#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

static bool ipc_fail_once;
static bool activation_fail_once;

static int fail_ipc_unlink(const char *path)
{
    if (ipc_fail_once) {
        ipc_fail_once = false;
        errno = EACCES;
        return -1;
    }
    return unlink(path);
}

static int fail_activation_unlink(const char *path)
{
    if (activation_fail_once) {
        activation_fail_once = false;
        errno = EACCES;
        return -1;
    }
    return unlink(path);
}

static int write_units(const char *root)
{
    char body[512];

    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/app.sock\nService=app\n", root);
    return nx_tmp_write(root, "app.service",
                        "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                        "TimeoutStopSec=2\n") &&
           nx_tmp_write(root, "app.socket", body);
}

static void nx_test_stop_unlink_failure_retries_and_owns_paths(void)
{
    char root[256];
    char state[320];
    char control[384];
    char sock_path[384];
    nx_runtime runtime;
    nx_error first;
    bool found = false;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "cleanup-retry")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(sock_path, sizeof(sock_path), "%s/app.sock", root);
    NX_CHECK(mkdir(state, 0700) == 0);
    NX_CHECK(write_units(root));

    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", control), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK(access(control, F_OK) == 0);
    NX_CHECK(access(sock_path, F_OK) == 0);

    ipc_fail_once = true;
    activation_fail_once = true;
    runtime.ipc.unlink_hook = fail_ipc_unlink;
    runtime.activation.unlink_hook = fail_activation_unlink;
    first = nx_runtime_stop(&runtime);
    NX_CHECK(first != NX_OK);
    NX_CHECK(runtime.started == false);
    NX_CHECK(runtime.stopping == true);
    NX_CHECK(runtime.ipc.started == false);
    NX_CHECK(runtime.ipc.path_owned == true);
    NX_CHECK(runtime.ipc.path[0] != '\0');
    NX_CHECK(access(control, F_OK) == 0);
    NX_CHECK(runtime.activation.socket_count > 0);
    NX_CHECK(runtime.activation.cleanup_pending == true);
    for (i = 0; i < runtime.activation.socket_count; i++) {
        if (runtime.activation.sockets[i].owns_path) {
            found = true;
            NX_CHECK(runtime.activation.sockets[i].fd == -1);
            NX_CHECK(runtime.activation.sockets[i].unix_path[0] != '\0');
        }
    }
    NX_CHECK(found);
    NX_CHECK(access(sock_path, F_OK) == 0);
    NX_CHECK(strstr(nx_runtime_error(&runtime), "ipc:") != NULL);
    NX_CHECK(strstr(nx_runtime_error(&runtime), "activation:") != NULL);

    /* A runtime with owned cleanup work must not be silently reinitialized. */
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_ERR_CONFLICT);
    NX_CHECK(strstr(nx_runtime_error(&runtime), "cleanup") != NULL);

    NX_CHECK_INT(nx_runtime_step(&runtime, 0), NX_OK);
    NX_CHECK(runtime.stopping == false);
    NX_CHECK(runtime.ipc.path_owned == false);
    NX_CHECK(runtime.ipc.path[0] == '\0');
    NX_CHECK_INT(runtime.activation.socket_count, 0);
    NX_CHECK(runtime.activation.cleanup_pending == false);
    NX_CHECK(runtime.activation.prepared == false);
    NX_CHECK(access(control, F_OK) != 0);
    NX_CHECK(access(sock_path, F_OK) != 0);
    nx_runtime_close(&runtime);
}


static void nx_test_start_rollback_retains_cleanup_ownership(void)
{
    char root[256];
    char state[320];
    char control[384];
    char sock_path[384];
    nx_runtime runtime;
    FILE *fp;
    nx_error err;

    if (!nx_tmp_make(root, sizeof(root), "cleanup-start")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(sock_path, sizeof(sock_path), "%s/app.sock", root);
    NX_CHECK(mkdir(state, 0700) == 0);
    NX_CHECK(write_units(root));
    fp = fopen(control, "w");
    NX_CHECK(fp != NULL);
    if (fp != NULL) {
        (void)fputs("not a socket\n", fp);
        (void)fclose(fp);
    }

    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", control), NX_OK);
    activation_fail_once = true;
    runtime.activation.unlink_hook = fail_activation_unlink;
    err = nx_runtime_start(&runtime);
    NX_CHECK(err != NX_OK);
    NX_CHECK(runtime.started == false);
    NX_CHECK(runtime.stopping == true);
    NX_CHECK(runtime.activation.socket_count > 0);
    NX_CHECK(runtime.activation.cleanup_pending == true);
    NX_CHECK(access(sock_path, F_OK) == 0);
    NX_CHECK(strstr(nx_runtime_error(&runtime), "rollback:") != NULL);
    NX_CHECK(strstr(nx_runtime_error(&runtime), "activation:") != NULL);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_ERR_CONFLICT);

    NX_CHECK(unlink(control) == 0);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    NX_CHECK(runtime.stopping == false);
    NX_CHECK_INT(runtime.activation.socket_count, 0);
    NX_CHECK(runtime.activation.cleanup_pending == false);
    NX_CHECK(access(sock_path, F_OK) != 0);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_stop_unlink_failure_retries_and_owns_paths);
    NX_RUN(nx_test_start_rollback_retains_cleanup_ownership);
    NX_TEST_END();
}
