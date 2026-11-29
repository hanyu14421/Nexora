#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static int connect_control(const char *path)
{
    struct sockaddr_un addr;
    int fd;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    if (strlen(path) >= sizeof(addr.sun_path)) {
        (void)close(fd);
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static int read_line_wait(nx_runtime *runtime, int fd, char *out, size_t cap, unsigned timeout_ms)
{
    unsigned waited = 0;
    size_t used = 0;

    while (waited <= timeout_ms && used + 1 < cap) {
        ssize_t n = recv(fd, out + used, cap - used - 1, MSG_DONTWAIT);
        if (n > 0) {
            char *nl;
            used += (size_t)n;
            out[used] = '\0';
            nl = strchr(out, '\n');
            if (nl != NULL) {
                *nl = '\0';
                return 1;
            }
            continue;
        }
        if (n == 0) {
            out[used] = '\0';
            return used > 0;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            return 0;
        }
        (void)nx_runtime_poll(runtime, 0);
        sleep_ms(1);
        waited++;
    }
    out[used] = '\0';
    return used > 0;
}

static int send_command(int fd, const char *line)
{
    char buf[768];

    (void)snprintf(buf, sizeof(buf), "%s\n", line);
    return send(fd, buf, strlen(buf), 0) == (ssize_t)strlen(buf);
}

static uint64_t line_request_id(const char *line)
{
    const char *p = strstr(line, "req=");

    return p == NULL ? 0 : strtoull(p + 4, NULL, 10);
}

static int prepare_runtime(nx_runtime *runtime, char *root, size_t root_cap, char *state,
                           size_t state_cap, char *control, size_t control_cap, const char *tag)
{
    nx_error err;

    if (!nx_tmp_make(root, root_cap, tag)) {
        return 0;
    }
    (void)snprintf(state, state_cap, "%s/state", root);
    (void)snprintf(control, control_cap, "%s/control.sock", state);
    if (!nx_tmp_write(root, "app.service",
                      "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                      "TimeoutStopSec=2\n")) {
        return 0;
    }
    nx_runtime_init(runtime);
    err = nx_runtime_load(runtime, root, state, "none", control);
    if (err != NX_OK) {
        return 0;
    }
    return nx_runtime_start(runtime) == NX_OK;
}

static void nx_test_commands_and_request_ids(void)
{
    char root[256];
    char state[320];
    char control[384];
    char line[512];
    nx_runtime runtime;
    int fd;
    uint64_t last = 0;
    uint64_t id;

    if (!prepare_runtime(&runtime, root, sizeof(root), state, sizeof(state), control,
                         sizeof(control), "ipc-proto")) {
        NX_CHECK(false);
        return;
    }
    fd = connect_control(control);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 300));
        NX_CHECK(strstr(line, "OK welcome") != NULL);

        NX_CHECK(send_command(fd, ""));
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "ERR empty") != NULL);
        NX_CHECK(line_request_id(line) > last);
        last = line_request_id(line);

        NX_CHECK(send_command(fd, "status"));
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "ERR missing-unit") != NULL);
        NX_CHECK(line_request_id(line) > last);
        last = line_request_id(line);

        NX_CHECK(send_command(fd, "bogus"));
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "ERR bad-command") != NULL);
        NX_CHECK(line_request_id(line) > last);
        last = line_request_id(line);

        NX_CHECK(send_command(fd, "status nope"));
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "ERR not-found") != NULL);
        id = line_request_id(line);
        NX_CHECK(id > last);
        last = id;

        NX_CHECK(send_command(fd, "ping"));
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "OK pong") != NULL);
        NX_CHECK(line_request_id(line) > last);
        (void)close(fd);
    }
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_overlong_line_is_closed(void)
{
    char root[256];
    char state[320];
    char control[384];
    char line[512];
    char junk[600];
    nx_runtime runtime;
    int fd;

    if (!prepare_runtime(&runtime, root, sizeof(root), state, sizeof(state), control,
                         sizeof(control), "ipc-long")) {
        NX_CHECK(false);
        return;
    }
    fd = connect_control(control);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 300));
        NX_CHECK(strstr(line, "OK welcome") != NULL);
        memset(junk, 'x', sizeof(junk));
        NX_CHECK(send(fd, junk, sizeof(junk), 0) == (ssize_t)sizeof(junk));
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 300));
        NX_CHECK(strstr(line, "ERR line-too-long") != NULL);
        (void)close(fd);
    }
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_client_limit(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    int fds[NX_IPC_MAX_CLIENTS + 1];
    size_t i;

    if (!prepare_runtime(&runtime, root, sizeof(root), state, sizeof(state), control,
                         sizeof(control), "ipc-limit")) {
        NX_CHECK(false);
        return;
    }
    for (i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) {
        fds[i] = connect_control(control);
        NX_CHECK(fds[i] >= 0);
    }
    (void)nx_runtime_poll(&runtime, 0);
    NX_CHECK_INT(runtime.ipc.accepted, NX_IPC_MAX_CLIENTS);
    NX_CHECK(runtime.ipc.rejected >= 1);
    for (i = 0; i < sizeof(fds) / sizeof(fds[0]); i++) {
        if (fds[i] >= 0) {
            (void)close(fds[i]);
        }
    }
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}


/* A second Manager must never unlink a live control socket: the first one
 * keeps serving and the newcomer is refused. */
static void nx_test_second_server_conflicts(void)
{
    char root_a[256];
    char state_a[320];
    char control_a[384];
    char root_b[256];
    char state_b[320];
    char line[512];
    nx_runtime a;
    nx_runtime b;
    int fd;

    if (!prepare_runtime(&a, root_a, sizeof(root_a), state_a, sizeof(state_a), control_a,
                         sizeof(control_a), "ipc-own-a")) {
        NX_CHECK(false);
        return;
    }
    if (!nx_tmp_make(root_b, sizeof(root_b), "ipc-own-b")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state_b, sizeof(state_b), "%s/state", root_b);
    if (!nx_tmp_write(root_b, "app.service",
                      "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                      "TimeoutStopSec=2\n")) {
        NX_CHECK(false);
        return;
    }
    nx_runtime_init(&b);
    NX_CHECK_INT(nx_runtime_load(&b, root_b, state_b, "none", control_a), NX_OK);
    NX_CHECK(nx_runtime_start(&b) != NX_OK);

    fd = connect_control(control_a);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(read_line_wait(&a, fd, line, sizeof(line), 300));
        NX_CHECK(strstr(line, "OK welcome") != NULL);
        (void)close(fd);
    }
    nx_runtime_close(&b);
    NX_CHECK_INT(nx_runtime_stop(&a), NX_OK);
    nx_runtime_close(&a);
}

/* quit tears the connection down: commands sharing the same buffer must not
 * be executed afterwards. */
static void nx_test_quit_discards_trailing_commands(void)
{
    char root[256];
    char state[320];
    char control[384];
    char line[512];
    nx_runtime runtime;
    int fd;
    int lines = 0;
    unsigned waited = 0;

    if (!prepare_runtime(&runtime, root, sizeof(root), state, sizeof(state), control,
                         sizeof(control), "ipc-quit")) {
        NX_CHECK(false);
        return;
    }
    fd = connect_control(control);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(read_line_wait(&runtime, fd, line, sizeof(line), 300));
        NX_CHECK(strstr(line, "OK welcome") != NULL);
        NX_CHECK(send(fd, "quit\nstart app\n", strlen("quit\nstart app\n"), 0) ==
                 (ssize_t)strlen("quit\nstart app\n"));
        while (waited < 300) {
            ssize_t n = recv(fd, line, sizeof(line) - 1, MSG_DONTWAIT);
            if (n > 0) {
                ssize_t k;
                line[n] = '\0';
                for (k = 0; k < n; k++) {
                    if (line[k] == '\n') {
                        lines++;
                    }
                }
                continue;
            }
            if (n == 0) {
                break;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                break;
            }
            (void)nx_runtime_poll(&runtime, 0);
            sleep_ms(1);
            waited++;
        }
        NX_CHECK_INT(lines, 1); /* the quit reply only */
        NX_CHECK_INT(nx_manager_state(&runtime.manager, "app"), NX_SERVICE_STOPPED);
        (void)close(fd);
    }
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_commands_and_request_ids);
    NX_RUN(nx_test_overlong_line_is_closed);
    NX_RUN(nx_test_client_limit);
    NX_RUN(nx_test_second_server_conflicts);
    NX_RUN(nx_test_quit_discards_trailing_commands);
    NX_TEST_END();
}
