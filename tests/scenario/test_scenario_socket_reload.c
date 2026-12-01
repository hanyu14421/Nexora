/* L5 scenario: `nx ctl reload-sockets` re-reads a live socket unit, keeps the
 * existing listener, binds the newly added address and lets the new address
 * trigger the associated service through the normal activation path.
 */
#define _POSIX_C_SOURCE 200809L

#include "scenario_runtime.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static int write_socket(const char *root, int with_second)
{
    char body[1400];

    if (with_second) {
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s/a.sock\nListenStream=%s/b.sock\n"
                       "SocketMode=0600\nService=svc.service\n",
                       root, root);
    } else {
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s/a.sock\nSocketMode=0600\n"
                       "Service=svc.service\n",
                       root);
    }
    return nx_tmp_write(root, "sock.socket", body);
}

static int write_socket_invalid(const char *root)
{
    char body[1200];

    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/a.sock\n"
                   "ListenStream=%s/missing/b.sock\nSocketMode=0600\n"
                   "Service=svc.service\n",
                   root, root);
    return nx_tmp_write(root, "sock.socket", body);
}

static int write_service(const char *root)
{
    char body[1200];

    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'echo $$ > %s/svc.pid; exec /bin/sleep 30'\n"
                   "TimeoutStopSec=2\n",
                   root);
    return nx_tmp_write(root, "svc.service", body);
}

static int unix_connect(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;

    if (fd < 0) {
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    (void)snprintf(sa.sun_path, sizeof(sa.sun_path), "%.107s", path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static void test_socket_reload_keeps_old_and_binds_new(void)
{
    char root[256];
    char state[320];
    char control[384];
    char a_sock[384];
    char b_sock[384];
    char pid_file[384];
    char out[2048];
    pid_t runtime = -1;
    pid_t svc_pid = 0;
    pid_t next_pid = 0;
    pid_t tracked[2];
    int conn = -1;

    if (!nx_tmp_make(root, sizeof(root), "scenario-socket-reload")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(a_sock, sizeof(a_sock), "%s/a.sock", root);
    (void)snprintf(b_sock, sizeof(b_sock), "%s/b.sock", root);
    (void)snprintf(pid_file, sizeof(pid_file), "%s/svc.pid", root);
    NX_REQUIRE(write_service(root));
    NX_REQUIRE(write_socket(root, 0));
    NX_REQUIRE(mkdir(state, 0700) == 0 || access(state, F_OK) == 0);
    runtime = start_runtime(root, state);
    NX_REQUIRE(runtime > 0);

    if (!wait_for_path(control, 50) || !wait_for_path(a_sock, 50)) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (write_socket(root, 1) == 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (run_ctl(control, "reload-sockets", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "OK reload-sockets") != NULL);
    NX_CHECK(wait_for_path(b_sock, 50));
    NX_CHECK(access(a_sock, F_OK) == 0);

    /* Connect to the old address first: reload must leave it accepting. */
    conn = unix_connect(a_sock);
    if (conn < 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (!wait_for_path(pid_file, 50) || !read_pid(pid_file, &svc_pid)) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(kill(svc_pid, 0) == 0);
    if (run_ctl(control, "status svc", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "state=running") != NULL);
    (void)close(conn);
    conn = -1;

    if (run_ctl(control, "stop svc", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(wait_for_gone(svc_pid, 50));

    /* The new address must trigger a fresh start after the prior stop. */
    conn = unix_connect(b_sock);
    if (conn < 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (!wait_for_pid_change(pid_file, svc_pid, &next_pid, 50)) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(next_pid != svc_pid);
    NX_CHECK(kill(next_pid, 0) == 0);
    svc_pid = next_pid;
    if (run_ctl(control, "status svc", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "state=running") != NULL);

    if (run_ctl(control, "stop svc", out, sizeof(out)) != 0) {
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
    if (conn >= 0) {
        (void)close(conn);
    }
    tracked[0] = svc_pid;
    tracked[1] = next_pid;
    scenario_cleanup(runtime, control, root, tracked, 2);
}

static void test_socket_reload_failure_keeps_old(void)
{
    char root[256];
    char state[320];
    char control[384];
    char a_sock[384];
    char pid_file[384];
    char out[2048];
    pid_t runtime = -1;
    pid_t svc_pid = 0;
    pid_t tracked[1];
    int conn = -1;

    if (!nx_tmp_make(root, sizeof(root), "scenario-socket-reload-fail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(a_sock, sizeof(a_sock), "%s/a.sock", root);
    (void)snprintf(pid_file, sizeof(pid_file), "%s/svc.pid", root);
    NX_REQUIRE(write_service(root));
    NX_REQUIRE(write_socket(root, 0));
    NX_REQUIRE(mkdir(state, 0700) == 0 || access(state, F_OK) == 0);
    runtime = start_runtime(root, state);
    NX_REQUIRE(runtime > 0);

    if (!wait_for_path(control, 50) || !wait_for_path(a_sock, 50)) {
        NX_CHECK(false);
        goto cleanup;
    }
    /* A regular file at the new path's parent forces bind() to fail without
     * touching the already-bound a.sock listener. */
    if (nx_tmp_write(root, "missing", "not-a-directory") == 0 ||
        write_socket_invalid(root) == 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (run_ctl(control, "reload-sockets", out, sizeof(out)) != 1) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "ERR reload-sockets") != NULL);
    NX_CHECK(access(a_sock, F_OK) == 0);

    /* The failed reload must not disarm or close the old listener. */
    conn = unix_connect(a_sock);
    if (conn < 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    if (!wait_for_path(pid_file, 50) || !read_pid(pid_file, &svc_pid)) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(kill(svc_pid, 0) == 0);
    if (run_ctl(control, "status svc", out, sizeof(out)) != 0) {
        NX_CHECK(false);
        goto cleanup;
    }
    NX_CHECK(strstr(out, "state=running") != NULL);

    if (run_ctl(control, "stop svc", out, sizeof(out)) != 0) {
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
    if (conn >= 0) {
        (void)close(conn);
    }
    tracked[0] = svc_pid;
    scenario_cleanup(runtime, control, root, tracked, 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_socket_reload_keeps_old_and_binds_new);
    NX_RUN(test_socket_reload_failure_keeps_old);
    NX_TEST_END();
}
