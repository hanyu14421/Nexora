#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "nexora/activation/socket.h"
#include "../../src/activation/socket-internal.h"

static int parse_unit_text(const char *dir, const char *text, nx_socket_unit *unit,
                           nx_unit_diag *diag)
{
    char path[512];

    if (!nx_tmp_write(dir, "probe.socket", text)) {
        return 0;
    }
    (void)snprintf(path, sizeof(path), "%s/probe.socket", dir);
    return nx_socket_unit_parse_file(path, unit, diag) == NX_OK;
}

static int parse_unit(const char *dir, nx_socket_unit *unit, nx_unit_diag *diag)
{
    return parse_unit_text(dir, "[Socket]\nListenStream=127.0.0.1:0\nService=echo\n",
                           unit, diag);
}

static int make_listener(char *dir, char *path, int *fd)
{
    int s;

    if (!nx_tmp_make(dir, 256, "sockflags")) {
        return 0;
    }
    snprintf(path, 320, "%s/listen.sock", dir);
    s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) {
        return 0;
    }
    {
        struct sockaddr_un un;
        memset(&un, 0, sizeof(un));
        un.sun_family = AF_UNIX;
        snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", path);
        if (bind(s, (struct sockaddr *)&un, sizeof(un)) != 0) {
            (void)close(s);
            return 0;
        }
        if (listen(s, 4) != 0) {
            (void)close(s);
            return 0;
        }
    }
    *fd = s;
    return 1;
}

static bool flag_budget_cloexec;
static bool flag_budget_nonblock;

static bool fail_flag_hook(int fd, bool cloexec)
{
    (void)fd;
    if (cloexec && flag_budget_cloexec) {
        flag_budget_cloexec = false;
        return false;
    }
    if (!cloexec && flag_budget_nonblock) {
        flag_budget_nonblock = false;
        return false;
    }
    return true;
}

static void nx_test_flag_failures_rollback(void)
{
    char dir[256];
    char path[320];
    nx_socket_unit unit;
    nx_unit_diag diag;
    nx_activation act;
    int fd;

    NX_REQUIRE(make_listener(dir, path, &fd));
    NX_CHECK(parse_unit_text(dir, "[Socket]\nListenStream=127.0.0.1:0\nService=echo\n",
                             &unit, &diag));
    nx_activation_init(&act);
    nx_socket_set_flag_hook(fail_flag_hook);
    flag_budget_cloexec = true;
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_ERR_IO);
    NX_CHECK(strstr(nx_activation_error(&act), "cannot set CLOEXEC") != NULL);
    NX_CHECK(fcntl(fd, F_GETFD) < 0);
    NX_CHECK_INT(act.socket_count, 0);
    nx_socket_set_flag_hook(NULL);
    nx_activation_close(&act);
    (void)unlink(path);

    NX_REQUIRE(make_listener(dir, path, &fd));
    NX_CHECK(parse_unit_text(dir, "[Socket]\nListenStream=127.0.0.1:0\nService=echo\n"
                             "Accept=yes\nMaxConnections=1\n", &unit, &diag));
    NX_CHECK(unit.accept);
    nx_activation_init(&act);
    nx_socket_set_flag_hook(fail_flag_hook);
    flag_budget_cloexec = false;
    flag_budget_nonblock = true;
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_ERR_IO);
    NX_CHECK(strstr(nx_activation_error(&act), "cannot set nonblocking") != NULL);
    NX_CHECK(fcntl(fd, F_GETFD) < 0);
    NX_CHECK_INT(act.socket_count, 0);
    nx_socket_set_flag_hook(NULL);
    nx_activation_close(&act);
    (void)unlink(path);
}

static void nx_test_import_rejects_non_listener(void)
{
    char dir[256];
    nx_socket_unit unit;
    nx_unit_diag diag;
    nx_activation act;
    int sv[2];
    int fd;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "socknonlisten"));
    NX_CHECK(parse_unit(dir, &unit, &diag));
    NX_REQUIRE_INT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    nx_activation_init(&act);
    fd = sv[0];
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(strstr(nx_activation_error(&act), "not a confirmed listener") != NULL);
    NX_CHECK(fcntl(fd, F_GETFD) < 0);
    NX_CHECK_INT(errno, EBADF);
    NX_CHECK_INT(act.socket_count, 0);
    close(sv[1]);
    nx_activation_close(&act);
}

static void nx_test_closed_listener_reports_pollnval(void)
{
    char dir[256];
    char path[320];
    nx_socket_unit unit;
    nx_unit_diag diag;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    int fd;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "sockpollnval"));
    NX_CHECK(parse_unit(dir, &unit, &diag));
    NX_REQUIRE((fd = socket(AF_UNIX, SOCK_STREAM, 0)) >= 0);
    (void)snprintf(path, sizeof(path), "%s/listen.sock", dir);
    {
        struct sockaddr_un un;
        memset(&un, 0, sizeof(un));
        un.sun_family = AF_UNIX;
        (void)snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", path);
        NX_REQUIRE_INT(bind(fd, (struct sockaddr *)&un, sizeof(un)), 0);
        NX_REQUIRE_INT(listen(fd, 4), 0);
    }
    nx_activation_init(&act);
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_OK);
    NX_CHECK_INT(act.socket_count, 1);
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    close(act.sockets[0].fd);
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_ERR_IO);
    NX_CHECK(!ready);
    NX_CHECK(strstr(nx_activation_error(&act), "POLLNVAL") != NULL);
    nx_activation_close(&act);
    (void)unlink(path);
}

static int injected_accept_errno;

static int fail_accept(int fd)
{
    (void)fd;
    errno = injected_accept_errno;
    return -1;
}

/* EMFILE is transient backpressure, not a dead endpoint: the listener must
 * stay owned and queued, then resume without rebuilding. */
static void nx_test_accept_emfile_pauses_and_resumes(void)
{
    char dir[256];
    char path[320];
    nx_socket_unit unit;
    nx_unit_diag diag;
    nx_activation act;
    nx_activation_request req;
    struct sockaddr_un un;
    bool ready = true;
    int fd;
    int client;

    NX_REQUIRE(make_listener(dir, path, &fd));
    NX_CHECK(parse_unit_text(dir, "[Socket]\nListenStream=127.0.0.1:0\nService=echo\n"
                             "Accept=yes\nMaxConnections=1\n", &unit, &diag));
    nx_activation_init(&act);
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_OK);
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    client = socket(AF_UNIX, SOCK_STREAM, 0);
    NX_REQUIRE(client >= 0);
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX;
    (void)snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", path);
    NX_REQUIRE(connect(client, (struct sockaddr *)&un, sizeof(un)) == 0);

    nx_socket_set_accept_hook(fail_accept);
    injected_accept_errno = EMFILE;
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(!ready);
    NX_CHECK_INT(act.sockets[0].state, NX_SOCKET_STATE_PAUSED);
    NX_CHECK(strstr(act.sockets[0].last_error, "accept deferred") != NULL);

    nx_socket_set_accept_hook(NULL);
    NX_CHECK_INT(nx_activation_set_backpressure_endpoint(&act, 0, act.sockets[0].generation, false),
                 NX_OK);
    NX_CHECK_INT(nx_activation_wait(&act, 0, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.kind, NX_ACTIVATION_CONNECTION);
    NX_CHECK_INT(req.fd_count, 1);
    nx_activation_packet_close(&req);

    nx_activation_close(&act);
    close(client);
    (void)unlink(path);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_import_rejects_non_listener);
    NX_RUN(nx_test_closed_listener_reports_pollnval);
    NX_RUN(nx_test_flag_failures_rollback);
    NX_RUN(nx_test_accept_emfile_pauses_and_resumes);
    NX_TEST_END();
}
