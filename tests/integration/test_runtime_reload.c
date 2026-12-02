#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

static int write_service(const char *root)
{
    return nx_tmp_write(root, "app.service",
                        "[Service]\nType=simple\nExecStart=/bin/true\n");
}

static int write_socket(const char *root, const char *body)
{
    return nx_tmp_write(root, "app.socket", body);
}

static void socket_body(char *out, size_t cap, const char *root, const char *extra)
{
    (void)snprintf(out, cap, "[Socket]\nListenStream=%s/s0.sock\n%s"
                   "Service=app\n", root, extra);
}

static int exists(const char *path)
{
    return access(path, F_OK) == 0;
}

static void nx_test_reload_add_reject_and_cleanup(void)
{
    char root[256];
    char state[320];
    char control[384];
    char s0[384];
    char s1[384];
    char body[768];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "rt-reload")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(s0, sizeof(s0), "%s/s0.sock", root);
    (void)snprintf(s1, sizeof(s1), "%s/s1.sock", root);
    (void)mkdir(state, 0700);
    NX_CHECK(write_service(root));
    socket_body(body, sizeof(body), root, "");
    NX_CHECK(write_socket(root, body));

    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", control), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 1);
    NX_CHECK(exists(s0));

    /* Add a second endpoint: both listeners must exist. */
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/s0.sock\nListenStream=%s/s1.sock\n"
                   "Service=app\n", root, root);
    NX_CHECK(write_socket(root, body));
    NX_CHECK_INT(nx_runtime_reload_sockets(&runtime), NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 2);
    NX_CHECK(exists(s0));
    NX_CHECK(exists(s1));

    /* Parse failure leaves the live two-listener set untouched. */
    NX_CHECK(write_socket(root, "[Socket]\nListenStream=\n"));
    NX_CHECK(nx_runtime_reload_sockets(&runtime) != NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 2);
    NX_CHECK(exists(s0));
    NX_CHECK(exists(s1));

    /* Unresolved service link must be rejected without touching listeners. */
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/s0.sock\nListenStream=%s/s1.sock\n"
                   "Service=missing\n", root, root);
    NX_CHECK(write_socket(root, body));
    NX_CHECK(nx_runtime_reload_sockets(&runtime) != NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 2);
    NX_CHECK(exists(s0));
    NX_CHECK(exists(s1));

    /* Removing the socket unit closes and unlinks all listeners. */
    {
        char path[512];
        (void)snprintf(path, sizeof(path), "%s/app.socket", root);
        NX_CHECK(unlink(path) == 0);
    }
    NX_CHECK_INT(nx_runtime_reload_sockets(&runtime), NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 0);
    NX_CHECK(!exists(s0));
    NX_CHECK(!exists(s1));

    /* A later reload can bind again after the empty transition. */
    socket_body(body, sizeof(body), root, "");
    NX_CHECK(write_socket(root, body));
    NX_CHECK_INT(nx_runtime_reload_sockets(&runtime), NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 1);
    NX_CHECK(exists(s0));

    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    NX_CHECK(!exists(s0));
    nx_runtime_close(&runtime);
    NX_CHECK(!exists(s0));
    NX_CHECK(!exists(s1));
}


static int open_fd_count(void)
{
    DIR *dir = opendir("/proc/self/fd");
    struct dirent *entry;
    int count = 0;

    if (dir == NULL) return -1;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
            count++;
        }
    }
    (void)closedir(dir);
    return count;
}

static void nx_test_reload_partial_bind_failure_keeps_old_listener(void)
{
    char root[256];
    char state[320];
    char control[384];
    char s0[384];
    char s1[384];
    char s2[384];
    char body[1024];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "rt-reload-partial")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(s0, sizeof(s0), "%s/s0.sock", root);
    (void)snprintf(s1, sizeof(s1), "%s/s1.sock", root);
    (void)snprintf(s2, sizeof(s2), "%s/s2.sock", root);
    (void)mkdir(state, 0700);
    NX_CHECK(write_service(root));
    socket_body(body, sizeof(body), root, "");
    NX_CHECK(write_socket(root, body));

    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", control), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 1);
    NX_CHECK(exists(s0));

    /* s1 would bind, s2 is a directory and must fail: the whole reload
     * transaction has to roll back to the original single listener. */
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/s0.sock\nListenStream=%s/s1.sock\n"
                   "ListenStream=%s/s2.sock\nService=app\n", root, root, root);
    NX_CHECK(write_socket(root, body));
    NX_CHECK(mkdir(s2, 0700) == 0);
    NX_CHECK(nx_runtime_reload_sockets(&runtime) != NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 1);
    NX_CHECK(exists(s0));
    NX_CHECK(!exists(s1));
    NX_CHECK(exists(s2));

    /* Recover after removing the bind obstacle. */
    NX_CHECK(rmdir(s2) == 0);
    NX_CHECK_INT(nx_runtime_reload_sockets(&runtime), NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 3);
    NX_CHECK(exists(s0));
    NX_CHECK(exists(s1));
    NX_CHECK(exists(s2));

    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
    NX_CHECK(!exists(s0));
    NX_CHECK(!exists(s1));
}

static void nx_test_reload_probe_cleanup_keeps_old_and_fds(void)
{
    char root[256];
    char state[320];
    char control[384];
    char s0[384];
    char body[768];
    nx_runtime runtime;
    int before;
    int after;

    if (!nx_tmp_make(root, sizeof(root), "rt-reload-probe")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(s0, sizeof(s0), "%s/s0.sock", root);
    (void)mkdir(state, 0700);
    NX_CHECK(write_service(root));
    socket_body(body, sizeof(body), root, "");
    NX_CHECK(write_socket(root, body));

    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", control), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(runtime.activation.socket_count, 1);

    for (int i = 0; i < 3; i++) {
        NX_CHECK(write_socket(root, "[Socket]\nListenStream=\n"));
        NX_CHECK(nx_runtime_reload_sockets(&runtime) != NX_OK);
        NX_CHECK_INT(runtime.activation.socket_count, 1);
        NX_CHECK(exists(s0));
    }
    before = open_fd_count();
    for (int i = 0; i < 50; i++) {
        NX_CHECK(write_socket(root, "[Socket]\nListenStream=\n"));
        NX_CHECK(nx_runtime_reload_sockets(&runtime) != NX_OK);
        NX_CHECK_INT(runtime.activation.socket_count, 1);
        NX_CHECK(exists(s0));

        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s/s0.sock\nService=missing\n", root);
        NX_CHECK(write_socket(root, body));
        NX_CHECK(nx_runtime_reload_sockets(&runtime) != NX_OK);
        NX_CHECK_INT(runtime.activation.socket_count, 1);
        NX_CHECK(exists(s0));
    }
    after = open_fd_count();
    NX_CHECK(before >= 0 && after == before);

    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
    NX_CHECK(!exists(s0));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_reload_add_reject_and_cleanup);
    NX_RUN(nx_test_reload_partial_bind_failure_keeps_old_listener);
    NX_RUN(nx_test_reload_probe_cleanup_keeps_old_and_fds);
    NX_TEST_END();
}
