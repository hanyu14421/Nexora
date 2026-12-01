#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "nexora/activation/socket.h"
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
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int setup_units(const char *root, const char *exec_path)
{
    char service[512];
    char socket_text[512];

    (void)snprintf(service, sizeof(service),
                   "[Service]\nType=simple\nExecStart=%.400s\nTimeoutStopSec=2\n", exec_path);
    (void)snprintf(socket_text, sizeof(socket_text),
                   "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nMaxConnections=8\n"
                   "MaxConnectionsPerSource=1\nService=source\n");
    return nx_tmp_write(root, "source.service", service) &&
           nx_tmp_write(root, "source.socket", socket_text);
}

static int prepare_all(nx_manager *mgr, nx_activation *act, const char *root)
{
    nx_unit_diag diag;

    nx_manager_init(mgr);
    if (nx_manager_load_dir(mgr, root, &diag) != NX_OK) {
        return 0;
    }
    if (nx_activation_load_dir(act, root, &diag) != NX_OK) {
        return 0;
    }
    return nx_activation_prepare(act) == NX_OK;
}

static unsigned long now_ms(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)ts.tv_sec * 1000ul + (unsigned long)(ts.tv_nsec / 1000000);
}

static size_t find_active_instance(const nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        if (mgr->instances[i].active) {
            return i;
        }
    }
    return SIZE_MAX;
}

static int wait_instances_zero(nx_manager *mgr)
{
    unsigned long deadline = now_ms() + 1500ul;

    while (now_ms() < deadline) {
        (void)nx_manager_poll(mgr, 0);
        if (nx_manager_instance_count(mgr) == 0) {
            return 1;
        }
        {
            struct timespec ts = {0, 10 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return nx_manager_instance_count(mgr) == 0;
}


static void nx_test_trigger_limit(void)
{
    char root[256];
    nx_activation act;
    nx_unit_diag diag;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    unsigned i;
    int clients[3];

    if (!nx_tmp_make(root, sizeof(root), "triglimit")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "trig.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 0.6\n"));
    NX_CHECK(nx_tmp_write(root, "trig.socket",
                          "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\n"
                          "MaxConnections=8\nTriggerLimitBurst=2\n"
                          "TriggerLimitIntervalSec=1\nService=trig\n"));
    nx_activation_init(&act);
    NX_REQUIRE_INT(nx_activation_load_dir(&act, root, &diag), NX_OK);
    NX_REQUIRE_INT(nx_activation_prepare(&act), NX_OK);
    port = nx_activation_bound_port(&act, "trig");
    for (i = 0; i < 3; i++) {
        clients[i] = tcp_connect(port);
        NX_REQUIRE(clients[i] >= 0);
    }
    for (i = 0; i < 2; i++) {
        NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
        NX_CHECK(ready);
        close(req.fds[0]);
        req.fds[0] = -1;
    }
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_ERR_IO);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_FAILED);
    NX_CHECK(strstr(act.sockets[0].last_error, "trigger limit exceeded") != NULL);
    for (i = 0; i < 3; i++) {
        close(clients[i]);
    }
    nx_activation_close(&act);
}
static void nx_test_per_source_connection_limit(void)
{
    char root[256];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int first;
    int second;

    if (!nx_tmp_make(root, sizeof(root), "acceptsource")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(setup_units(root, "/bin/sleep 0.6"));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "source");
    first = tcp_connect(port);
    second = tcp_connect(port);
    NX_REQUIRE(first >= 0 && second >= 0);

    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK_STR(req.peer, "inet:127.0.0.1");
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_OK);
    {
        size_t slot = find_active_instance(&mgr);
        nx_connection_info info;

        NX_REQUIRE(slot != SIZE_MAX);
        NX_REQUIRE(nx_manager_connection_at(&mgr, slot, &info));
        NX_CHECK_STR(info.service, "source");
        NX_CHECK_STR(info.socket, "source");
        NX_CHECK(info.socket_generation != 0);
        NX_CHECK_STR(info.peer, "inet:127.0.0.1");
        NX_CHECK_INT(info.max_handlers, 8);
        NX_CHECK_INT(info.max_handlers_per_source, 1);
        NX_CHECK(info.id[0] != '\0');
    }
    NX_CHECK_INT(nx_manager_connection_count_service(&mgr, "source"), 1);
    NX_CHECK_INT(nx_manager_connection_count_socket(&mgr, "source", "source"), 1);

    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK_STR(req.peer, "inet:127.0.0.1");
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_ERR_CONFLICT);

    close(first);
    close(second);
    NX_CHECK(wait_instances_zero(&mgr));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_activation_close(&act);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_per_source_connection_limit);
    NX_RUN(nx_test_trigger_limit);
    NX_TEST_END();
}
