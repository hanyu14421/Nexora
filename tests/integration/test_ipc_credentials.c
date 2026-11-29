#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <stdio.h>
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
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static int read_line(nx_runtime *runtime, int fd, char *out, size_t cap, unsigned timeout_ms)
{
    unsigned waited = 0;
    size_t used = 0;

    while (waited <= timeout_ms && used + 1 < cap) {
        ssize_t n = recv(fd, out + used, cap - used - 1, MSG_DONTWAIT);
        if (n > 0) {
            used += (size_t)n;
            out[used] = '\0';
            if (memchr(out, '\n', used) != NULL) {
                char *nl = strchr(out, '\n');
                if (nl != NULL) {
                    *nl = '\0';
                }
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

static int fail_credentials(int fd, uid_t *uid, pid_t *pid)
{
    (void)fd;
    (void)uid;
    (void)pid;
    return -1;
}

static int foreign_credentials(int fd, uid_t *uid, pid_t *pid)
{
    (void)fd;
    *uid = geteuid() == 0 ? (uid_t)1 : (uid_t)(geteuid() + 1);
    *pid = getpid();
    return 0;
}

static int self_credentials(int fd, uid_t *uid, pid_t *pid)
{
    (void)fd;
    *uid = geteuid();
    *pid = getpid();
    return 0;
}

static int connect_and_poll(nx_runtime *runtime, const char *path)
{
    int fd = connect_control(path);

    if (fd < 0) {
        return -1;
    }
    for (unsigned i = 0; i < 10; i++) {
        (void)nx_runtime_poll(runtime, 0);
        sleep_ms(1);
    }
    return fd;
}

static void nx_test_credentials_fail_closed(void)
{
    char root[256];
    char state[320];
    char control[384];
    char line[256];
    nx_runtime runtime;
    nx_error err;
    unsigned accepted;
    unsigned rejected;
    int fd;

    if (!nx_tmp_make(root, sizeof(root), "ipc-cred")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(nx_tmp_write(root, "app.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=2\n"));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);

    /* Credential read failure must reject, not fall through as trusted. */
    runtime.ipc.peercred_reader = fail_credentials;
    accepted = runtime.ipc.accepted;
    rejected = runtime.ipc.rejected;
    fd = connect_and_poll(&runtime, control);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(read_line(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "ERR unauthorized") != NULL);
        (void)close(fd);
    }
    NX_CHECK_INT(runtime.ipc.accepted, accepted);
    NX_CHECK_INT(runtime.ipc.rejected, rejected + 1);

    /* A successfully read but foreign UID is still rejected. */
    runtime.ipc.peercred_reader = foreign_credentials;
    accepted = runtime.ipc.accepted;
    rejected = runtime.ipc.rejected;
    fd = connect_and_poll(&runtime, control);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(read_line(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "ERR unauthorized") != NULL);
        (void)close(fd);
    }
    NX_CHECK_INT(runtime.ipc.accepted, accepted);
    NX_CHECK_INT(runtime.ipc.rejected, rejected + 1);

    /* The hook can admit the current euid, and the normal SO_PEERCRED path
     * still accepts a later connection after the hook is removed. */
    runtime.ipc.peercred_reader = self_credentials;
    accepted = runtime.ipc.accepted;
    fd = connect_and_poll(&runtime, control);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(read_line(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "OK welcome") != NULL);
        (void)close(fd);
    }
    NX_CHECK_INT(runtime.ipc.accepted, accepted + 1);

    runtime.ipc.peercred_reader = NULL;
    accepted = runtime.ipc.accepted;
    fd = connect_and_poll(&runtime, control);
    NX_REQUIRE(fd >= 0);
    if (fd >= 0) {
        NX_CHECK(read_line(&runtime, fd, line, sizeof(line), 200));
        NX_CHECK(strstr(line, "OK welcome") != NULL);
        (void)close(fd);
    }
    NX_CHECK_INT(runtime.ipc.accepted, accepted + 1);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_credentials_fail_closed);
    NX_TEST_END();
}
