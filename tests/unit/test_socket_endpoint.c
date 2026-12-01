#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "nexora/activation/socket.h"

static bool make_dual_activation(nx_activation *act)
{
    nx_socket_unit unit;

    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "dual");
    (void)snprintf(unit.service, sizeof(unit.service), "app");
    unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[0].kind = NX_SOCKET_KIND_STREAM;
    (void)snprintf(unit.endpoints[0].address, sizeof(unit.endpoints[0].address),
                   "127.0.0.1:0");
    unit.endpoints[1].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[1].kind = NX_SOCKET_KIND_STREAM;
    (void)snprintf(unit.endpoints[1].address, sizeof(unit.endpoints[1].address),
                   "127.0.0.1:0");
    unit.endpoint_count = 2;
    unit.backlog = 8;
    unit.accept = true;
    unit.max_connections = 8;
    (void)snprintf(unit.fd_name, sizeof(unit.fd_name), "conn");

    nx_activation_init(act);
    act->units[0] = unit;
    act->unit_count = 1;
    return nx_activation_prepare(act) == NX_OK;
}

static int tcp_connect_port(unsigned port)
{
    int fd;
    struct sockaddr_in sa;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int fd_readable(int fd)
{
    struct pollfd pfd;

    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    return poll(&pfd, 1, 0) == 1 && (pfd.revents & POLLIN) != 0;
}

static void nx_test_endpoint_backpressure_isolation(void)
{
    nx_activation act;
    uint64_t gen0;

    NX_CHECK(make_dual_activation(&act));
    NX_REQUIRE_INT(act.socket_count, 2);
    NX_CHECK_STR(act.sockets[0].name, "dual");
    NX_CHECK_STR(act.sockets[1].name, "dual");
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);
    NX_CHECK_INT(act.sockets[1].state, NX_SOCKET_STATE_LISTENING);
    gen0 = act.sockets[0].generation;

    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, gen0, true), NX_OK);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_PAUSED);
    NX_CHECK_INT(act.sockets[1].state, NX_SOCKET_STATE_LISTENING);

    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 2, gen0, true),
                 NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, gen0 + 100, true),
                 NX_ERR_CONFLICT);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_PAUSED);

    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(
                     &act, 1, act.sockets[1].generation, true), NX_OK);
    NX_CHECK_INT(act.sockets[1].state, NX_SOCKET_STATE_PAUSED);

    /* The compatibility name API covers every endpoint with that name. */
    nx_activation_set_backpressure(&act, "dual", false);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);
    NX_CHECK_INT(act.sockets[1].state, NX_SOCKET_STATE_LISTENING);
    nx_activation_set_backpressure(&act, "dual", true);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_PAUSED);
    NX_CHECK_INT(act.sockets[1].state, NX_SOCKET_STATE_PAUSED);
    nx_activation_set_backpressure(&act, "dual", false);

    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
}

static void nx_test_round_robin_across_endpoints(void)
{
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    int c0a, c0b, c1;

    NX_CHECK(make_dual_activation(&act));
    NX_REQUIRE_INT(act.socket_count, 2);
    NX_REQUIRE(act.sockets[0].port != 0);
    NX_REQUIRE(act.sockets[1].port != 0);

    /* Two clients on endpoint 0, one on endpoint 1. A FIFO scan would accept
     * endpoint 0 twice; the round-robin cursor must visit endpoint 1 next. */
    c0a = tcp_connect_port(act.sockets[0].port);
    c0b = tcp_connect_port(act.sockets[0].port);
    c1 = tcp_connect_port(act.sockets[1].port);
    NX_REQUIRE(c0a >= 0);
    NX_REQUIRE(c0b >= 0);
    NX_REQUIRE(c1 >= 0);

    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.fd_count, 1);
    nx_activation_packet_close(&req);

    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.fd_count, 1);
    nx_activation_packet_close(&req);

    /* Endpoint 0 still has its second client queued; endpoint 1 is drained. */
    NX_CHECK(fd_readable(act.sockets[0].fd));
    NX_CHECK(!fd_readable(act.sockets[1].fd));

    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(ready);
    nx_activation_packet_close(&req);

    close(c0a);
    close(c0b);
    close(c1);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
}

typedef struct {
    unsigned requests;
} event_probe;

static void event_request_cb(nx_activation_request *request, nx_error error, void *user)
{
    event_probe *probe = user;

    NX_CHECK_INT(error, NX_OK);
    if (request != NULL) {
        probe->requests++;
        nx_activation_packet_close(request);
    }
}

typedef struct {
    nx_activation *act;
    char dir[256];
    nx_unit_diag diag;
    nx_error reload_err;
    unsigned requests;
    unsigned reloads;
} reload_probe;

static void reloading_event_cb(nx_activation_request *request, nx_error error, void *user)
{
    reload_probe *probe = user;

    NX_CHECK_INT(error, NX_OK);
    if (request == NULL) {
        return;
    }
    probe->requests++;
    nx_activation_packet_close(request);
    if (probe->reloads == 0) {
        probe->reloads++;
        probe->reload_err = nx_activation_reload(probe->act, probe->dir, &probe->diag);
    }
}

static void nx_test_reload_inside_event_callback(void)
{
    nx_activation act;
    nx_event_loop *loop;
    nx_unit_diag diag;
    reload_probe probe = {0};
    int client;

    NX_REQUIRE(nx_tmp_make(probe.dir, sizeof(probe.dir), "e5cb"));
    NX_REQUIRE(nx_tmp_write(probe.dir, "api.socket",
                            "[Socket]\nListenStream=127.0.0.1:0\nService=app\nAccept=yes\n"));
    nx_activation_init(&act);
    NX_REQUIRE_INT(nx_activation_load_dir(&act, probe.dir, &diag), NX_OK);
    NX_REQUIRE_INT(nx_activation_prepare(&act), NX_OK);
    probe.act = &act;
    loop = nx_event_new();
    NX_REQUIRE(loop != NULL);
    NX_CHECK_INT(nx_activation_attach_event(&act, loop, reloading_event_cb, &probe), NX_OK);

    client = tcp_connect_port(act.sockets[0].port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_event_run(loop, 20) >= 1, 1);
    NX_CHECK_INT(probe.reloads, 1);
    NX_CHECK_INT(probe.reload_err, NX_OK);

    NX_CHECK(act.sockets[0].event_source != NULL);
    client = tcp_connect_port(act.sockets[0].port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_event_run(loop, 20) >= 1, 1);
    NX_CHECK_INT(probe.requests, 2);

    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    nx_event_free(loop);
}

static void nx_test_event_sources_follow_endpoint_state(void)
{
    nx_activation act;
    nx_event_loop *loop;
    event_probe probe = {0};
    uint64_t gen0;
    int client;

    NX_CHECK(make_dual_activation(&act));
    loop = nx_event_new();
    NX_REQUIRE(loop != NULL);
    NX_CHECK_INT(nx_activation_attach_event(&act, loop, event_request_cb, &probe), NX_OK);
    NX_CHECK(act.sockets[0].event_source != NULL);
    NX_CHECK(act.sockets[1].event_source != NULL);

    client = tcp_connect_port(act.sockets[0].port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_event_run(loop, 20) >= 1, 1);
    NX_CHECK_INT(probe.requests, 1);
    close(client);

    gen0 = act.sockets[0].generation;
    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, gen0, true), NX_OK);
    client = tcp_connect_port(act.sockets[0].port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_event_run(loop, 20), 0);
    NX_CHECK_INT(probe.requests, 1);

    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, gen0, false), NX_OK);
    NX_CHECK_INT(nx_event_run(loop, 20) >= 1, 1);
    NX_CHECK_INT(probe.requests, 2);
    close(client);

    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(act.sockets[0].event_source == NULL);
    nx_event_free(loop);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_endpoint_backpressure_isolation);
    NX_RUN(nx_test_round_robin_across_endpoints);
    NX_RUN(nx_test_event_sources_follow_endpoint_state);
    NX_RUN(nx_test_reload_inside_event_callback);
    NX_TEST_END();
}
