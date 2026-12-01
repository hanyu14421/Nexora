#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <arpa/inet.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "nexora/activation/socket.h"
#include "nexora/runtime/runtime.h"
#include "nexora/service/manager.h"

static int tcp_connect(unsigned port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;

    if (fd < 0) {
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)(void *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static uint64_t now_ms(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

typedef bool (*wait_fn)(nx_runtime *runtime, void *ctx);

static bool wait_for(nx_runtime *runtime, wait_fn fn, void *ctx, unsigned timeout_ms)
{
    uint64_t deadline = now_ms() + timeout_ms;

    while (now_ms() <= deadline) {
        (void)nx_runtime_poll(runtime, 0);
        if (fn(runtime, ctx)) {
            return true;
        }
        {
            struct timespec ts = {0, 5 * 1000 * 1000};

            (void)nanosleep(&ts, NULL);
        }
    }
    return false;
}

static bool active_is_one(nx_runtime *runtime, void *ctx)
{
    (void)ctx;
    return nx_manager_connection_count(&runtime->manager) == 1;
}

static bool active_is_zero(nx_runtime *runtime, void *ctx)
{
    (void)ctx;
    return nx_manager_connection_count(&runtime->manager) == 0;
}

static bool accepted_at_least_two(nx_runtime *runtime, void *ctx)
{
    const nx_socket_runtime *rt = nx_activation_find(&runtime->activation, "conn");

    (void)ctx;
    return rt != NULL && rt->connections_accepted >= 2;
}

static bool rejected_once(nx_runtime *runtime, void *ctx)
{
    const nx_socket_runtime *rt = nx_activation_find(&runtime->activation, "conn");

    (void)ctx;
    return rt != NULL && rt->connections_rejected >= 1;
}

static int start_runtime(nx_runtime *runtime, const char *root, const char *state,
                         const char *control)
{
    nx_runtime_init(runtime);
    if (nx_runtime_load(runtime, root, state, "none", control) != NX_OK) {
        return 0;
    }
    return nx_runtime_start(runtime) == NX_OK;
}

static void write_units(const char *root, const char *socket_body)
{
    NX_REQUIRE(nx_tmp_write(root, "conn.service",
                            "[Service]\nType=simple\nExecStart=/bin/sleep 1\n"
                            "TimeoutStopSec=1\n"));
    NX_REQUIRE(nx_tmp_write(root, "conn.socket", socket_body));
}

static void test_connection_limit_pauses_accept(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    const nx_socket_runtime *sock;
    nx_connection_info info;
    unsigned port;
    size_t slot = SIZE_MAX;
    int first;
    int second;

    if (!nx_tmp_make(root, sizeof(root), "conn-limit")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    write_units(root,
                "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\n"
                "MaxConnections=1\nService=conn\n");
    NX_REQUIRE(start_runtime(&runtime, root, state, control));
    port = nx_activation_bound_port(&runtime.activation, "conn");
    NX_REQUIRE(port > 0);

    first = tcp_connect(port);
    NX_REQUIRE(first >= 0);
    NX_REQUIRE(wait_for(&runtime, active_is_one, NULL, 1500));
    for (slot = 0; slot < NX_INSTANCE_MAX; slot++) {
        if (nx_manager_connection_at(&runtime.manager, slot, &info)) {
            break;
        }
    }
    NX_REQUIRE(slot < NX_INSTANCE_MAX);
    NX_CHECK_STR(info.service, "conn");
    NX_CHECK_STR(info.socket, "conn");
    NX_CHECK(info.socket_generation != 0);
    NX_CHECK_STR(info.peer, "inet:127.0.0.1");
    NX_CHECK_INT(info.max_handlers, 1);
    NX_CHECK(info.id[0] != '\0');

    sock = nx_activation_find(&runtime.activation, "conn");
    NX_REQUIRE(sock != NULL);
    NX_CHECK_INT(sock->connections_accepted, 1);
    NX_CHECK_INT(sock->connections_rejected, 0);

    second = tcp_connect(port);
    NX_REQUIRE(second >= 0);
    (void)nx_runtime_poll(&runtime, 0);
    sock = nx_activation_find(&runtime.activation, "conn");
    NX_REQUIRE(sock != NULL);
    NX_CHECK_INT(sock->state, NX_SOCKET_STATE_PAUSED);
    NX_CHECK(strstr(sock->pause_reason, "connection limit") != NULL);
    NX_CHECK_INT(sock->connections_accepted, 1);

    NX_REQUIRE(wait_for(&runtime, active_is_zero, NULL, 2500));
    NX_REQUIRE(wait_for(&runtime, accepted_at_least_two, NULL, 2000));
    sock = nx_activation_find(&runtime.activation, "conn");
    NX_REQUIRE(sock != NULL);
    NX_CHECK_INT(sock->state, NX_SOCKET_STATE_LISTENING);
    NX_CHECK(sock->pause_reason[0] == '\0');

    close(first);
    close(second);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void test_per_source_rejection_is_observable(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    const nx_socket_runtime *sock;
    unsigned port;
    int first;
    int second;

    if (!nx_tmp_make(root, sizeof(root), "conn-source")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    write_units(root,
                "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\n"
                "MaxConnections=8\nMaxConnectionsPerSource=1\nService=conn\n");
    NX_REQUIRE(start_runtime(&runtime, root, state, control));
    port = nx_activation_bound_port(&runtime.activation, "conn");
    NX_REQUIRE(port > 0);

    first = tcp_connect(port);
    second = tcp_connect(port);
    NX_REQUIRE(first >= 0 && second >= 0);
    NX_REQUIRE(wait_for(&runtime, active_is_one, NULL, 1500));
    NX_REQUIRE(wait_for(&runtime, rejected_once, NULL, 1500));

    sock = nx_activation_find(&runtime.activation, "conn");
    NX_REQUIRE(sock != NULL);
    NX_CHECK_INT(sock->connections_accepted, 1);
    NX_CHECK_INT(sock->connections_rejected, 1);
    NX_CHECK(strstr(sock->last_connection_error, "per-source") != NULL);
    NX_CHECK_INT(sock->state, NX_SOCKET_STATE_LISTENING);

    close(first);
    close(second);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_connection_limit_pauses_accept);
    NX_RUN(test_per_source_rejection_is_observable);
    NX_TEST_END();
}
