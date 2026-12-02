#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "nexora/activation/socket.h"

static int write_unit(const char *dir, const char *body)
{
    return nx_tmp_write(dir, "app.socket", body);
}

static int connect_unix(const char *path)
{
    struct sockaddr_un addr;
    int fd;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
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

static void socket_text(char *out, size_t cap, const char *path, const char *extra)
{
    (void)snprintf(out, cap, "[Socket]\nListenStream=%s\n%sService=app\n", path, extra);
}

static int load_activation(nx_activation *act, const char *dir)
{
    nx_unit_diag diag;
    nx_activation_init(act);
    return nx_activation_load_dir(act, dir, &diag) == NX_OK;
}

static void nx_test_service_packet_owns_duplicated_listener(void)
{
    char dir[256];
    char path[384];
    char body[512];
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    int client;
    int listener;
    int packet_fd;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "sock-own-service"));
    (void)snprintf(path, sizeof(path), "%s/s0.sock", dir);
    socket_text(body, sizeof(body), path, "");
    NX_CHECK(write_unit(dir, body));
    NX_CHECK(load_activation(&act, dir));
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    NX_CHECK_INT(act.socket_count, 1);
    listener = act.sockets[0].fd;

    client = connect_unix(path);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.kind, NX_ACTIVATION_SERVICE);
    NX_CHECK_INT(req.fd_count, 1);
    packet_fd = req.fds[0];
    NX_CHECK(packet_fd >= 0);
    NX_CHECK(packet_fd != listener);
    {
        int flags = fcntl(packet_fd, F_GETFD);
        NX_CHECK(flags >= 0 && (flags & FD_CLOEXEC) != 0);
    }

    nx_activation_packet_close(&req);
    NX_CHECK_INT(req.fd_count, 0);
    NX_CHECK(fcntl(packet_fd, F_GETFD) < 0);
    nx_activation_packet_close(&req); /* idempotent */

    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access(path, F_OK) != 0);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK); /* idempotent */
    (void)close(client);
}

static void nx_test_connection_packet_owns_accepted_fd(void)
{
    char dir[256];
    char path[384];
    char body[512];
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    int client;
    int conn;
    char byte = 'x';

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "sock-own-connection"));
    (void)snprintf(path, sizeof(path), "%s/s0.sock", dir);
    socket_text(body, sizeof(body), path, "Accept=yes\n");
    NX_CHECK(write_unit(dir, body));
    NX_CHECK(load_activation(&act, dir));
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);

    client = connect_unix(path);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(write(client, &byte, 1), 1);
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.kind, NX_ACTIVATION_CONNECTION);
    NX_CHECK_INT(req.fd_count, 1);
    conn = req.fds[0];
    NX_CHECK(conn >= 0);
    NX_CHECK_INT(read(conn, &byte, 1), 1);

    nx_activation_packet_close(&req);
    NX_CHECK(fcntl(conn, F_GETFD) < 0);
    NX_CHECK_INT(act.socket_count, 1);
    NX_CHECK(access(path, F_OK) == 0);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access(path, F_OK) != 0);
    (void)close(client);
}

static void nx_test_prepare_failure_rolls_back_all_listeners(void)
{
    char dir[256];
    char s0[384];
    char s1[384];
    char body[1024];
    nx_activation act;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "sock-prepare-fail"));
    (void)snprintf(s0, sizeof(s0), "%s/s0.sock", dir);
    (void)snprintf(s1, sizeof(s1), "%s/s1.sock", dir);
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s\nListenStream=%s\nService=app\n",
                   s0, s1);
    NX_CHECK(write_unit(dir, body));
    NX_CHECK(mkdir(s1, 0700) == 0);
    NX_CHECK(load_activation(&act, dir));
    NX_CHECK(nx_activation_prepare(&act) != NX_OK);
    NX_CHECK_INT(act.socket_count, 0);
    NX_CHECK(access(s0, F_OK) != 0);
    NX_CHECK(access(s1, F_OK) == 0);

    NX_CHECK(rmdir(s1) == 0);
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    NX_CHECK_INT(act.socket_count, 2);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access(s0, F_OK) != 0);
    NX_CHECK(access(s1, F_OK) != 0);
}

static void nx_test_reload_generation_rejects_stale_control(void)
{
    char dir[256];
    char s0[384];
    char s1[384];
    char body[512];
    nx_activation act;
    nx_unit_diag diag;
    uint64_t old_generation;
    uint64_t new_generation;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "sock-generation"));
    (void)snprintf(s0, sizeof(s0), "%s/s0.sock", dir);
    (void)snprintf(s1, sizeof(s1), "%s/s1.sock", dir);
    socket_text(body, sizeof(body), s0, "");
    NX_CHECK(write_unit(dir, body));
    NX_CHECK(load_activation(&act, dir));
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    old_generation = act.sockets[0].generation;
    NX_CHECK(old_generation != 0);

    socket_text(body, sizeof(body), s1, "");
    NX_CHECK(write_unit(dir, body));
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_OK);
    NX_CHECK_INT(act.socket_count, 1);
    new_generation = act.sockets[0].generation;
    NX_CHECK(new_generation != 0 && new_generation != old_generation);
    NX_CHECK(access(s0, F_OK) != 0);
    NX_CHECK(access(s1, F_OK) == 0);

    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, old_generation, true),
                 NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, new_generation, true), NX_OK);
    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, new_generation, false), NX_OK);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access(s1, F_OK) != 0);
}

static void nx_test_repeated_cycles_do_not_leak_fds(void)
{
    char dir[256];
    char path[384];
    char body[512];
    nx_activation act;
    nx_activation_request req;
    bool ready;
    int before;
    int after;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "sock-cycle"));
    (void)snprintf(path, sizeof(path), "%s/s0.sock", dir);
    socket_text(body, sizeof(body), path, "");
    NX_CHECK(write_unit(dir, body));

    for (int i = 0; i < 3; i++) {
        NX_CHECK(load_activation(&act, dir));
        NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
        NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    }
    before = open_fd_count();
    for (int i = 0; i < 50; i++) {
        int client;

        NX_CHECK(load_activation(&act, dir));
        NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
        client = connect_unix(path);
        NX_REQUIRE(client >= 0);
        ready = false;
        NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
        NX_CHECK(ready);
        nx_activation_packet_close(&req);
        NX_CHECK_INT(nx_activation_close(&act), NX_OK);
        (void)close(client);
    }
    after = open_fd_count();
    NX_CHECK(before >= 0 && after == before);
}


static void nx_test_wait_timeout_does_not_hand_out_fds(void)
{
    char dir[256];
    char path[384];
    char body[512];
    nx_activation act;
    nx_activation_request req;
    bool ready = true;
    int client;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "sock-wait-timeout"));
    (void)snprintf(path, sizeof(path), "%s/s0.sock", dir);
    socket_text(body, sizeof(body), path, "");
    NX_CHECK(write_unit(dir, body));
    NX_CHECK(load_activation(&act, dir));
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    client = connect_unix(path);
    NX_REQUIRE(client >= 0);

    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(ready);
    nx_activation_packet_close(&req);
    NX_CHECK_INT(req.fd_count, 0);

    /* No new connection: the next bounded wait must not synthesize an empty
     * ready packet or leak a packet fd. */
    ready = true;
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(!ready);
    NX_CHECK_INT(req.fd_count, 0);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    (void)close(client);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_service_packet_owns_duplicated_listener);
    NX_RUN(nx_test_connection_packet_owns_accepted_fd);
    NX_RUN(nx_test_wait_timeout_does_not_hand_out_fds);
    NX_RUN(nx_test_prepare_failure_rolls_back_all_listeners);
    NX_RUN(nx_test_reload_generation_rejects_stale_control);
    NX_RUN(nx_test_repeated_cycles_do_not_leak_fds);
    NX_TEST_END();
}
