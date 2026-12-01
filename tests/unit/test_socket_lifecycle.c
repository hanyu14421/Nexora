#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <fcntl.h>
#include <linux/netlink.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "activation-poll.h"
#include "nexora/activation/socket.h"

static void unused_poll_helper(void) __attribute__((unused));

static void unused_poll_helper(void)
{
    (void)nx_activation_poll_timeout;
    (void)nx_tmp_write;
}

static bool make_activation(nx_activation *act, const char *path)
{
    nx_socket_unit unit;

    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "life");
    (void)snprintf(unit.service, sizeof(unit.service), "app");
    unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[0].kind = NX_SOCKET_KIND_STREAM;
    (void)snprintf(unit.endpoints[0].address, sizeof(unit.endpoints[0].address), "%.255s",
                   path);
    unit.endpoint_count = 1;
    unit.backlog = 4;
    unit.mode = 0600;
    unit.mode_set = true;

    nx_activation_init(act);
    act->units[0] = unit;
    act->unit_count = 1;
    return nx_activation_prepare(act) == NX_OK;
}

static int make_listener(const char *path)
{
    int fd;
    struct sockaddr_un un;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX;
    (void)snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", path);
    (void)unlink(path);
    if (bind(fd, (struct sockaddr *)&un, sizeof(un)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void import_unit(nx_socket_unit *unit, const char *name)
{
    memset(unit, 0, sizeof(*unit));
    (void)snprintf(unit->name, sizeof(unit->name), "%s", name);
    (void)snprintf(unit->service, sizeof(unit->service), "app");
}

static void nx_test_poll_timeout_clamp(void)
{
    NX_CHECK_INT(nx_activation_poll_timeout(0), 0);
    NX_CHECK_INT(nx_activation_poll_timeout(1000), 1000);
    NX_CHECK_INT(nx_activation_poll_timeout(INT_MAX), INT_MAX);
    NX_CHECK_INT(nx_activation_poll_timeout((unsigned)INT_MAX + 1u), INT_MAX);
    NX_CHECK_INT(nx_activation_poll_timeout(UINT_MAX), INT_MAX);
}

static void nx_test_bind_lifecycle(void)
{
    char root[256];
    char path[320];
    nx_activation act;
    nx_activation_request req;
    bool ready = false;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "socklife"));
    (void)snprintf(path, sizeof(path), "%s/life.sock", root);
    NX_CHECK(make_activation(&act, path));
    NX_REQUIRE_INT(act.socket_count, 1);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);
    NX_CHECK_STR(nx_socket_state_name(act.sockets[0].state), "listening");
    NX_CHECK_INT(act.sockets[0].unit_index, 0);
    NX_CHECK_INT(act.sockets[0].endpoint_index, 0);
    NX_CHECK(act.sockets[0].generation != 0);
    NX_CHECK_INT(act.sockets[0].generation, 1);
    NX_CHECK(act.sockets[0].fd >= 0);

    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(!ready);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);

    nx_activation_set_backpressure(&act, "life", true);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_PAUSED);
    NX_CHECK_STR(nx_socket_state_name(act.sockets[0].state), "paused");
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(!ready);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_PAUSED);

    nx_activation_set_backpressure(&act, "life", false);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);
    NX_CHECK_INT(act.sockets[0].generation, 1);

    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_STOPPED);
    NX_CHECK_STR(nx_socket_state_name(act.sockets[0].state), "stopped");
    NX_CHECK_INT(act.sockets[0].fd, -1);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK_INT(act.socket_generation, 1);
}

static void nx_test_generation_and_poll_identity(void)
{
    char root[256];
    char path_a[320];
    char path_b[320];
    char path_c[320];
    nx_activation act;
    nx_socket_unit unit;
    nx_activation_request req;
    bool ready = false;
    uint64_t old_generation;
    int fd;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "sockgen"));
    (void)snprintf(path_a, sizeof(path_a), "%s/a.sock", root);
    (void)snprintf(path_b, sizeof(path_b), "%s/b.sock", root);
    (void)snprintf(path_c, sizeof(path_c), "%s/c.sock", root);
    import_unit(&unit, "imported");

    nx_activation_init(&act);
    fd = make_listener(path_a);
    NX_REQUIRE(fd >= 0);
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_OK);
    NX_CHECK_INT(act.socket_count, 1);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);
    NX_CHECK_INT(act.sockets[0].unit_index, NX_SOCKET_INDEX_NONE);
    NX_CHECK_INT(act.sockets[0].endpoint_index, NX_SOCKET_INDEX_NONE);
    NX_CHECK_INT(act.sockets[0].generation, 1);

    fd = make_listener(path_b);
    NX_REQUIRE(fd >= 0);
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_OK);
    NX_CHECK_INT(act.socket_count, 2);
    NX_CHECK_INT(act.sockets[1].generation, 2);
    NX_CHECK_INT(act.sockets[0].generation, 1);
    NX_CHECK(nx_activation_prepare(&act) == NX_OK);

    /* Simulate a descriptor closed behind the runtime's back: poll must
     * identify the endpoint and fail it, not just return a generic IO. */
    close(act.sockets[0].fd);
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_ERR_IO);
    NX_CHECK(!ready);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_FAILED);
    NX_CHECK(strstr(act.sockets[0].last_error, "POLLNVAL") != NULL);
    NX_CHECK_INT(act.sockets[1].state, NX_SOCKET_STATE_LISTENING);

    old_generation = act.sockets[0].generation;
    /* A failed endpoint must still close idempotently and must not poison
     * the whole activation set. */
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_STOPPED);
    NX_CHECK_INT(act.sockets[1].state, NX_SOCKET_STATE_STOPPED);
    NX_CHECK(!act.cleanup_pending);

    fd = make_listener(path_c);
    NX_REQUIRE(fd >= 0);
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_OK);
    NX_CHECK_INT(act.sockets[0].generation, 3);
    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, old_generation, true),
                 NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(
                     &act, 0, act.sockets[0].generation, true), NX_OK);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_PAUSED);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    (void)unlink(path_c);
}

static void alarm_handler(int signo)
{
    (void)signo;
}

static void nx_test_poll_eintr_is_not_timeout(void)
{
    char root[256];
    char path[320];
    nx_activation act;
    nx_activation_request req;
    bool ready = true;
    struct sigaction sa, old_sa;
    struct itimerval timer, old_timer;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "sockeintr"));
    (void)snprintf(path, sizeof(path), "%s/eintr.sock", root);
    NX_CHECK(make_activation(&act, path));
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = alarm_handler;
    sigemptyset(&sa.sa_mask);
    NX_CHECK_INT(sigaction(SIGALRM, &sa, &old_sa), 0);
    memset(&timer, 0, sizeof(timer));
    timer.it_value.tv_sec = 0;
    timer.it_value.tv_usec = 100000;
    NX_CHECK_INT(setitimer(ITIMER_REAL, &timer, &old_timer), 0);

    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(!ready);
    NX_CHECK(strstr(nx_activation_error(&act), "poll interrupted") != NULL);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);
    NX_CHECK_INT(act.sockets[0].fd >= 0, 1);

    memset(&timer, 0, sizeof(timer));
    (void)setitimer(ITIMER_REAL, &timer, NULL);
    (void)sigaction(SIGALRM, &old_sa, NULL);
    (void)setitimer(ITIMER_REAL, &old_timer, NULL);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
}

static void nx_test_fifo_and_seqpacket(void)
{
    char root[256];
    char path[320];
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    nx_socket_unit unit;
    int writer;

    if (!nx_tmp_make(root, sizeof(root), "life-special")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(path, sizeof(path), "%s/feed.fifo", root);
    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "feed");
    (void)snprintf(unit.service, sizeof(unit.service), "app");
    unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[0].kind = NX_SOCKET_KIND_FIFO;
    (void)snprintf(unit.endpoints[0].address, sizeof(unit.endpoints[0].address), "%.255s",
                   path);
    unit.endpoint_count = 1;
    unit.mode = 0600;
    unit.mode_set = true;
    nx_activation_init(&act);
    act.units[0] = unit;
    act.unit_count = 1;
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    NX_CHECK_INT(act.sockets[0].kind, NX_SOCKET_KIND_FIFO);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);

    writer = open(path, O_WRONLY | O_NONBLOCK);
    NX_REQUIRE(writer >= 0);
    NX_CHECK_INT(write(writer, "x", 1), 1);
    NX_CHECK_INT(nx_activation_wait(&act, 10, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.kind, NX_ACTIVATION_SERVICE);
    NX_CHECK_INT(req.fd_count, 1);
    nx_activation_packet_close(&req);
    close(writer);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access(path, F_OK) != 0);

    (void)snprintf(path, sizeof(path), "%s/seq.sock", root);
    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "seq");
    (void)snprintf(unit.service, sizeof(unit.service), "app");
    unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[0].kind = NX_SOCKET_KIND_SEQPACKET;
    (void)snprintf(unit.endpoints[0].address, sizeof(unit.endpoints[0].address), "%.255s",
                   path);
    unit.endpoint_count = 1;
    unit.backlog = 4;
    unit.mode = 0600;
    unit.mode_set = true;
    nx_activation_init(&act);
    act.units[0] = unit;
    act.unit_count = 1;
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    NX_CHECK_INT(act.sockets[0].kind, NX_SOCKET_KIND_SEQPACKET);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_LISTENING);
    {
        int client = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        struct sockaddr_un un;

        NX_REQUIRE(client >= 0);
        memset(&un, 0, sizeof(un));
        un.sun_family = AF_UNIX;
        (void)snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", path);
        NX_REQUIRE(connect(client, (struct sockaddr *)&un, sizeof(un)) == 0);
        NX_CHECK_INT(nx_activation_wait(&act, 10, &req, &ready), NX_OK);
        NX_CHECK(ready);
        NX_CHECK_INT(req.kind, NX_ACTIVATION_SERVICE);
        NX_CHECK_INT(req.fd_count, 1);
        nx_activation_packet_close(&req);
        close(client);
    }
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
}


static void nx_test_directory_mode(void)
{
    char root[128];
    char path[256];
    char parent[256];
    nx_activation act;
    nx_socket_unit unit;
    struct stat st;

    if (!nx_tmp_make(root, sizeof(root), "dirmode")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(path, sizeof(path), "%s/deep/a/app.sock", root);
    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "dir");
    (void)snprintf(unit.service, sizeof(unit.service), "app");
    unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[0].kind = NX_SOCKET_KIND_STREAM;
    (void)snprintf(unit.endpoints[0].address, sizeof(unit.endpoints[0].address), "%s", path);
    unit.endpoint_count = 1;
    unit.mode = 0600;
    unit.mode_set = true;
    unit.directory_mode = 0700;
    unit.directory_mode_set = true;
    nx_activation_init(&act);
    act.units[0] = unit;
    act.unit_count = 1;
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    NX_CHECK(access(path, F_OK) == 0);
    (void)snprintf(parent, sizeof(parent), "%s/deep/a", root);
    NX_CHECK(stat(parent, &st) == 0);
    NX_CHECK(S_ISDIR(st.st_mode));
    NX_CHECK_INT(st.st_mode & 0777, 0700);
    nx_activation_close(&act);
    NX_CHECK(access(path, F_OK) != 0);
}

static void nx_test_netlink_and_special(void)
{
    nx_activation act;
    nx_activation_request req;
    nx_socket_unit unit;
    bool ready = false;

    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "events");
    (void)snprintf(unit.service, sizeof(unit.service), "app");
    unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[0].kind = NX_SOCKET_KIND_NETLINK;
    unit.endpoints[0].netlink_family = NETLINK_USERSOCK;
    unit.endpoints[0].netlink_groups = 0;
    (void)snprintf(unit.endpoints[0].address, sizeof(unit.endpoints[0].address),
                   "usersock 0");
    unit.endpoint_count = 1;
    nx_activation_init(&act);
    act.units[0] = unit;
    act.unit_count = 1;
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    NX_CHECK_INT(act.sockets[0].kind, NX_SOCKET_KIND_NETLINK);
    NX_CHECK(act.sockets[0].fd >= 0);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);

    memset(&unit, 0, sizeof(unit));
    (void)snprintf(unit.name, sizeof(unit.name), "special");
    (void)snprintf(unit.service, sizeof(unit.service), "app");
    unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    unit.endpoints[0].kind = NX_SOCKET_KIND_SPECIAL;
    (void)snprintf(unit.endpoints[0].address, sizeof(unit.endpoints[0].address), "/dev/null");
    unit.endpoint_count = 1;
    nx_activation_init(&act);
    act.units[0] = unit;
    act.unit_count = 1;
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.fd_count, 1);
    nx_activation_packet_close(&req);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access("/dev/null", F_OK) == 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_poll_timeout_clamp);
    NX_RUN(nx_test_bind_lifecycle);
    NX_RUN(nx_test_generation_and_poll_identity);
    NX_RUN(nx_test_poll_eintr_is_not_timeout);
    NX_RUN(nx_test_fifo_and_seqpacket);
    NX_RUN(nx_test_netlink_and_special);
    NX_RUN(nx_test_directory_mode);
    NX_TEST_END();
}
