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

static long elapsed_us(const struct timespec *before, const struct timespec *after)
{
    return (after->tv_sec - before->tv_sec) * 1000000L +
           (after->tv_nsec - before->tv_nsec) / 1000L;
}

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 14
/* GCC 14's analyzer follows earlier NX_CHECK failure paths and then reports
 * a non-existent leak at this socket creation. The helper is only test setup;
 * keep the suppression local instead of weakening product analysis. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-fd-leak"
#pragma GCC diagnostic ignored "-Wanalyzer-fd-phase-mismatch"
#endif
static int unix_connect(const char *path, int *out)
{
    struct sockaddr_un addr;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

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
    *out = fd;
    return 0;
}
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 14
#pragma GCC diagnostic pop
#endif

static int wait_running(nx_runtime *runtime, const char *name, unsigned timeout_ms,
                        long *max_poll_us)
{
    unsigned waited = 0;

    while (waited <= timeout_ms &&
           nx_manager_state(&runtime->manager, name) != NX_SERVICE_RUNNING) {
        struct timespec before;
        struct timespec after;
        (void)clock_gettime(CLOCK_MONOTONIC, &before);
        (void)nx_runtime_poll(runtime, 0);
        (void)clock_gettime(CLOCK_MONOTONIC, &after);
        if (max_poll_us != NULL && elapsed_us(&before, &after) > *max_poll_us) {
            *max_poll_us = elapsed_us(&before, &after);
        }
        sleep_ms(5);
        waited += 5;
    }
    return nx_manager_state(&runtime->manager, name) == NX_SERVICE_RUNNING;
}

static void write_slow_scripted(const char *root, const char *service)
{
    char body[512];

    (void)snprintf(body, sizeof(body),
                   "[Lifecycle]\nKind=scripted\n[Service]\n"
                   "ExecStart=/bin/sh -c 'sleep 1'\nTimeoutStartSec=3\n");
    NX_CHECK(nx_tmp_write(root, service, body));
}

/* A socket-triggered slow start returns to the runtime loop immediately; the
 * control plane stays responsive while the job advances. */
static void nx_test_socket_activation_is_async(void)
{
    char root[256];
    char state[320];
    char control[384];
    char sock_path[384];
    char body[768];
    char line[512];
    char buf[256];
    nx_runtime runtime;
    nx_error err;
    int trigger_fd;
    int ctl_fd;
    struct timespec before;
    struct timespec after;
    size_t used = 0;

    if (!nx_tmp_make(root, sizeof(root), "rt-async-sock")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(sock_path, sizeof(sock_path), "%s/app.sock", root);
    write_slow_scripted(root, "app.service");
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/app.sock\nService=app\n", root);
    NX_CHECK(nx_tmp_write(root, "app.socket", body));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);

    NX_REQUIRE_INT(unix_connect(sock_path, &trigger_fd), 0);
    NX_REQUIRE(trigger_fd >= 0);
    (void)clock_gettime(CLOCK_MONOTONIC, &before);
    (void)nx_runtime_poll(&runtime, 0);
    (void)clock_gettime(CLOCK_MONOTONIC, &after);
    NX_CHECK(elapsed_us(&before, &after) < 300000L);
    NX_CHECK_INT(runtime.socket_activations, 1);

    NX_REQUIRE_INT(unix_connect(control, &ctl_fd), 0);
    NX_REQUIRE(ctl_fd >= 0);
    if (ctl_fd >= 0) {
        ssize_t n = -1;
        unsigned welcome_waited = 0;
        while (welcome_waited < 500) {
            n = recv(ctl_fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
            if (n > 0) {
                break;
            }
            (void)nx_runtime_poll(&runtime, 0);
            sleep_ms(1);
            welcome_waited++;
        }
        NX_CHECK(n > 0);
        used = 0;
        NX_CHECK(send(ctl_fd, "ping\n", 5, 0) == 5);
        (void)clock_gettime(CLOCK_MONOTONIC, &before);
        {
            unsigned waited = 0;
            while (waited < 500) {
                n = recv(ctl_fd, buf + used, sizeof(buf) - 1 - used, MSG_DONTWAIT);
                if (n > 0) {
                    used += (size_t)n;
                    buf[used] = '\0';
                    if (strchr(buf, '\n') != NULL) {
                        break;
                    }
                } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    break;
                }
                (void)nx_runtime_poll(&runtime, 0);
                sleep_ms(1);
                waited++;
            }
        }
        (void)clock_gettime(CLOCK_MONOTONIC, &after);
        NX_CHECK(elapsed_us(&before, &after) < 500000L);
        (void)snprintf(line, sizeof(line), "%s", buf);
        NX_CHECK(strstr(line, "OK") != NULL || strstr(line, "pong") != NULL);
        (void)close(ctl_fd);
    }
    NX_CHECK(wait_running(&runtime, "app", 3000, NULL));
    (void)close(trigger_fd);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

/* A timer-triggered slow start must also return to the loop; otherwise the
 * poll that consumes the timer blocks for the whole start job. */
static void nx_test_timer_activation_is_async(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    nx_error err;
    unsigned waited = 0;
    long max_poll_us = 0;

    if (!nx_tmp_make(root, sizeof(root), "rt-async-timer")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    write_slow_scripted(root, "app.service");
    NX_CHECK(nx_tmp_write(root, "app.timer",
                          "[Timer]\nOnActiveSec=200ms\nAccuracySec=0\nUnit=app.service\n"));
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);

    while (waited < 3000 &&
           (runtime.timer_fires == 0 ||
            nx_manager_state(&runtime.manager, "app") != NX_SERVICE_RUNNING)) {
        struct timespec before;
        struct timespec after;
        (void)clock_gettime(CLOCK_MONOTONIC, &before);
        (void)nx_runtime_poll(&runtime, 0);
        (void)clock_gettime(CLOCK_MONOTONIC, &after);
        if (elapsed_us(&before, &after) > max_poll_us) {
            max_poll_us = elapsed_us(&before, &after);
        }
        sleep_ms(5);
        waited += 5;
    }
    NX_CHECK(runtime.timer_fires >= 1);
    NX_CHECK(max_poll_us < 600000L);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "app"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

/* One slow service must not pause unrelated socket listeners. B is triggered
 * while A is still STARTING; its activation must be accepted in the same
 * runtime loop instead of waiting for A to settle. */
static void nx_test_slow_socket_does_not_block_other_service(void)
{
    char root[256];
    char state[320];
    char control[384];
    char a_path[384];
    char b_path[384];
    nx_runtime runtime;
    nx_error err;
    int a_fd;
    int b_fd;
    unsigned waited = 0;

    if (!nx_tmp_make(root, sizeof(root), "rt-async-fair")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(a_path, sizeof(a_path), "%s/a.sock", root);
    (void)snprintf(b_path, sizeof(b_path), "%s/b.sock", root);
    write_slow_scripted(root, "a.service");
    NX_CHECK(nx_tmp_write(root, "b.service",
                          "[Lifecycle]\nKind=internal\nReady=immediate\n"));
    {
        char body[512];
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s\nService=a\n", a_path);
        NX_CHECK(nx_tmp_write(root, "a.socket", body));
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s\nService=b\n", b_path);
        NX_CHECK(nx_tmp_write(root, "b.socket", body));
    }
    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, root, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);

    NX_REQUIRE_INT(unix_connect(a_path, &a_fd), 0);
    NX_REQUIRE(a_fd >= 0);
    (void)nx_runtime_poll(&runtime, 0);
    /* The first poll accepts the request after the manager poll; the next
     * poll advances the queued start job to STARTING. */
    (void)nx_runtime_poll(&runtime, 0);
    NX_CHECK_INT(runtime.socket_activations, 1);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "a"), NX_SERVICE_STARTING);

    NX_REQUIRE_INT(unix_connect(b_path, &b_fd), 0);
    NX_REQUIRE(b_fd >= 0);
    while (waited < 300 && runtime.socket_activations < 2) {
        (void)nx_runtime_poll(&runtime, 0);
        sleep_ms(5);
        waited += 5;
    }
    NX_CHECK_INT(runtime.socket_activations, 2);
    NX_CHECK_INT(runtime.duplicate_suppressed, 0);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "a"), NX_SERVICE_STARTING);

    NX_CHECK(wait_running(&runtime, "b", 1000, NULL));
    NX_CHECK(wait_running(&runtime, "a", 5000, NULL));
    (void)close(a_fd);
    (void)close(b_fd);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_socket_activation_is_async);
    NX_RUN(nx_test_timer_activation_is_async);
    NX_RUN(nx_test_slow_socket_does_not_block_other_service);
    NX_TEST_END();
}
