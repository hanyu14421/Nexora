#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <arpa/inet.h>
#include <limits.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "nexora/activation/socket.h"
#include "nexora/service/manager.h"

#ifndef NX_ECHO_HELPER
#define NX_ECHO_HELPER "/nonexistent"
#endif

static int tcp_connect(unsigned port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    struct timeval tv = {2, 0};

    if (fd < 0) {
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int udp_client(unsigned port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in sa;
    struct timeval tv = {2, 0};

    if (fd < 0) {
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((unsigned short)port);
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int unix_connect(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    struct timeval tv = {2, 0};

    if (fd < 0) {
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    (void)snprintf(sa.sun_path, sizeof(sa.sun_path), "%.107s", path);
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void unix_dgram_client_path(const char *server, char *out, size_t cap)
{
    (void)snprintf(out, cap, "%.103s.c", server);
}

static int unix_dgram_client(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un sa;
    struct sockaddr_un local;
    struct timeval tv = {2, 0};
    char client_path[108];

    if (fd < 0) {
        return -1;
    }
    unix_dgram_client_path(path, client_path, sizeof(client_path));
    (void)unlink(client_path);
    memset(&local, 0, sizeof(local));
    local.sun_family = AF_UNIX;
    (void)snprintf(local.sun_path, sizeof(local.sun_path), "%s", client_path);
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) != 0) {
        close(fd);
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    (void)snprintf(sa.sun_path, sizeof(sa.sun_path), "%.107s", path);
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        (void)unlink(client_path);
        return -1;
    }
    return fd;
}

static int echo_roundtrip(int fd, const char *message)
{
    char buf[128];
    size_t n = strlen(message);
    ssize_t r;

    if (fd < 0) {
        return 0;
    }
    if (write(fd, message, n) != (ssize_t)n) {
        return 0;
    }
    r = read(fd, buf, sizeof(buf) - 1);
    if (r <= 0) {
        return 0;
    }
    buf[r] = '\0';
    return strncmp(buf, message, n) == 0 && buf[n] == '\n';
}

static int log_contains(const char *path, const char *needle)
{
    FILE *f = fopen(path, "r");
    char line[256];
    int found = 0;

    if (f == NULL) {
        return 0;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        if (strstr(line, needle) != NULL) {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

/* The CI container mounts the repository at a different absolute path than the
 * runner build directory, so a compile-time absolute helper path breaks there.
 * Resolve the sibling executable from /proc/self/exe instead. */
static const char *test_helper(void)
{
    static char path[PATH_MAX];
    static int resolved = 0;

    if (!resolved) {
        ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 1);
        if (n > 0) {
            char *slash;
            path[n] = '\0';
            slash = strrchr(path, '/');
            if (slash != NULL &&
                snprintf(slash + 1, sizeof(path) - (size_t)(slash - path) - 1,
                         "nx_test_echo_service") > 0 &&
                access(path, X_OK) == 0) {
                resolved = 1;
            }
        }
        if (!resolved) {
            (void)snprintf(path, sizeof(path), "%s", NX_ECHO_HELPER);
            resolved = 1;
        }
    }
    return path;
}

static int setup_units(const char *root, const char *socket_name, const char *socket_text,
                       const char *log_path)
{
    char service[1024];
    char file[96];

    (void)snprintf(service, sizeof(service),
                   "[Service]\nType=simple\nExecStart=%.900s\nTimeoutStopSec=2\n", test_helper());
    (void)snprintf(file, sizeof(file), "%s.service", socket_name);
    if (!nx_tmp_write(root, file, service)) {
        return 0;
    }
    (void)snprintf(file, sizeof(file), "%s.socket", socket_name);
    if (!nx_tmp_write(root, file, socket_text)) {
        return 0;
    }
    return setenv("NX_ECHO_LOG", log_path, 1) == 0;
}

static nx_error start_request(nx_manager *mgr, nx_activation_request *req)
{
    return nx_manager_start_activation(mgr, req);
}

static int prepare_all(nx_manager *mgr, nx_activation *act, const char *root)
{
    nx_manager_init(mgr);
    nx_unit_diag diag;

    if (nx_manager_load_dir(mgr, root, &diag) != NX_OK) {
        return 0;
    }
    if (nx_activation_load_dir(act, root, &diag) != NX_OK) {
        return 0;
    }
    return nx_activation_prepare(act) == NX_OK;
}

static void nx_test_tcp_activation_and_reactivation(void)
{
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;

    if (!nx_tmp_make(root, sizeof(root), "tcpact")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/echo.log", root);
    NX_CHECK(setup_units(root, "echo",
                         "[Socket]\nListenStream=127.0.0.1:0\nService=echo\nBacklog=8\n", log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "echo");
    NX_CHECK(port != 0);

    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_STR(req.service, "echo");
    NX_CHECK_INT(req.fd_count, 1);
    NX_CHECK_INT(start_request(&mgr, &req),
                 NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK(echo_roundtrip(client, "ping"));
    close(client);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(log_contains(log, "fds=1 type=1 family=2"));
    nx_activation_rearm(&act, "echo");

    /* The listener survived the service exit: a new connection activates again. */
    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(start_request(&mgr, &req),
                 NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK(echo_roundtrip(client, "again"));
    close(client);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_STOPPED, 1000), NX_OK);

    nx_activation_close(&act);
    NX_CHECK(tcp_connect(port) < 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_udp_activation(void)
{
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;
    char buf[64];

    if (!nx_tmp_make(root, sizeof(root), "udpact")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/echo.log", root);
    NX_CHECK(setup_units(root, "echo",
                         "[Socket]\nListenDatagram=127.0.0.1:0\nService=echo\n", log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "echo");
    client = udp_client(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK(write(client, "datagram", 8) == 8);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(start_request(&mgr, &req),
                 NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_RUNNING, 1000), NX_OK);
    memset(buf, 0, sizeof(buf));
    NX_CHECK(read(client, buf, sizeof(buf) - 1) == 8);
    NX_CHECK_STR(buf, "datagram");
    close(client);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(log_contains(log, "type=2 family=2"));
    nx_activation_close(&act);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_unix_stream_activation(void)
{
    char root[256];
    char sockpath[320];
    char log[320];
    char socket_text[512];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    int client;
    struct stat st;

    if (!nx_tmp_make(root, sizeof(root), "unixact")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(sockpath, sizeof(sockpath), "%s/echo.sock", root);
    (void)snprintf(log, sizeof(log), "%s/echo.log", root);
    (void)snprintf(socket_text, sizeof(socket_text),
                   "[Socket]\nListenStream=%s\nSocketMode=0600\nService=echo\n", sockpath);
    NX_CHECK(setup_units(root, "echo", socket_text, log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK_INT(stat(sockpath, &st), 0);
    NX_CHECK_INT(st.st_mode & 0777, 0600);
    client = unix_connect(sockpath);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(start_request(&mgr, &req),
                 NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK(echo_roundtrip(client, "unix"));
    close(client);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(log_contains(log, "family=1"));
    nx_activation_close(&act);
    NX_CHECK(access(sockpath, F_OK) != 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_unix_datagram_activation(void)
{
    char root[256];
    char sockpath[320];
    char log[320];
    char socket_text[512];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    int client;
    char buf[64];
    char client_path[108];

    if (!nx_tmp_make(root, sizeof(root), "unixdgram")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(sockpath, sizeof(sockpath), "%s/echo.dgram", root);
    (void)snprintf(log, sizeof(log), "%s/echo.log", root);
    (void)snprintf(socket_text, sizeof(socket_text),
                   "[Socket]\nListenDatagram=%s\nSocketMode=0600\nService=echo\n", sockpath);
    NX_CHECK(setup_units(root, "echo", socket_text, log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    client = unix_dgram_client(sockpath);
    NX_REQUIRE(client >= 0);
    NX_CHECK(write(client, "dgram", 5) == 5);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(start_request(&mgr, &req), NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_RUNNING, 1000), NX_OK);
    memset(buf, 0, sizeof(buf));
    NX_CHECK(read(client, buf, sizeof(buf) - 1) == 5);
    NX_CHECK_STR(buf, "dgram");
    close(client);
    unix_dgram_client_path(sockpath, client_path, sizeof(client_path));
    (void)unlink(client_path);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(log_contains(log, "type=2 family=1"));
    nx_activation_close(&act);
    NX_CHECK(access(sockpath, F_OK) != 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_two_socket_units_same_service(void)
{
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;

    if (!nx_tmp_make(root, sizeof(root), "twounits")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/echo.log", root);
    NX_CHECK(setup_units(root, "one",
                         "[Socket]\nListenStream=127.0.0.1:0\nService=one\n", log));
    NX_CHECK(nx_tmp_write(root, "two.socket",
                          "[Socket]\nListenStream=127.0.0.1:0\nService=one\n"));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK_INT(act.socket_count, 2);
    port = nx_activation_bound_port(&act, "one");
    NX_CHECK(port != 0);
    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.fd_count, 2);
    NX_CHECK_INT(start_request(&mgr, &req), NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "one", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK(echo_roundtrip(client, "both"));
    close(client);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "one", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(log_contains(log, "fds=2"));
    nx_activation_close(&act);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_multiple_sockets_one_service(void)
{
    char root[256];
    char log[320];
    char socket_text[512];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;

    if (!nx_tmp_make(root, sizeof(root), "multiact")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/echo.log", root);
    (void)snprintf(socket_text, sizeof(socket_text),
                   "[Socket]\nListenStream=127.0.0.1:0\n"
                   "ListenDatagram=127.0.0.1:0\nService=echo\n");
    NX_CHECK(setup_units(root, "echo", socket_text, log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "echo");
    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(req.fd_count, 2);
    NX_CHECK_INT(start_request(&mgr, &req),
                 NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK(echo_roundtrip(client, "multi"));
    close(client);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(log_contains(log, "fds=2"));
    nx_activation_close(&act);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_fd_budget_per_service(void)
{
    char root[256];
    nx_activation act;
    nx_unit_diag diag;
    static const char *big =
        "[Socket]\nListenStream=127.0.0.1:19001\nListenStream=127.0.0.1:19002\n"
        "ListenStream=127.0.0.1:19003\nListenStream=127.0.0.1:19004\n"
        "ListenDatagram=127.0.0.1:19081\nListenDatagram=127.0.0.1:19082\n"
        "ListenDatagram=127.0.0.1:19083\nListenDatagram=127.0.0.1:19084\nService=echo\n";

    if (!nx_tmp_make(root, sizeof(root), "fdlimit")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "big.socket", big));
    NX_CHECK(nx_tmp_write(root, "extra.socket",
                          "[Socket]\nListenStream=127.0.0.1:19005\nService=echo\n"));
    NX_CHECK(nx_tmp_write(root, "echo.service", "[Service]\nExecStart=/bin/true\n"));
    NX_CHECK_INT(nx_activation_load_dir(&act, root, &diag), NX_OK);
    NX_CHECK_INT(nx_activation_prepare(&act), NX_ERR_PARSE);
    NX_CHECK_INT(act.socket_count, 0);
    NX_CHECK(strstr(nx_activation_error(&act), "too many listeners") != NULL);
    nx_activation_close(&act);
}

static void nx_test_bind_failure_is_reported(void)
{
    char root[256];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_activation act;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "badbind")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "echo.socket",
                          "[Socket]\nListenStream=127.0.0.1:notaport\nService=echo\n"));
    NX_CHECK(nx_tmp_write(root, "echo.service", "[Service]\nExecStart=/bin/true\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_activation_load_dir(&act, root, &diag), NX_OK);
    NX_CHECK_INT(nx_activation_prepare(&act), NX_ERR_IO);
    NX_CHECK_INT(act.socket_count, 0);
    NX_CHECK(strstr(nx_activation_error(&act), "invalid port") != NULL);
    nx_activation_close(&act);
}

static void nx_test_missing_activation_service(void)
{
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;

    if (!nx_tmp_make(root, sizeof(root), "ghostact")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/echo.log", root);
    NX_CHECK(setup_units(root, "echo",
                         "[Socket]\nListenStream=127.0.0.1:0\nService=ghost\n", log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "echo");
    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_STR(req.service, "ghost");
    NX_CHECK_INT(start_request(&mgr, &req),
                 NX_ERR_NOT_FOUND);
    close(client);
    nx_activation_close(&act);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_tcp_activation_and_reactivation);
    NX_RUN(nx_test_udp_activation);
    NX_RUN(nx_test_unix_stream_activation);
    NX_RUN(nx_test_unix_datagram_activation);
    NX_RUN(nx_test_multiple_sockets_one_service);
    NX_RUN(nx_test_two_socket_units_same_service);
    NX_RUN(nx_test_fd_budget_per_service);
    NX_RUN(nx_test_bind_failure_is_reported);
    NX_RUN(nx_test_missing_activation_service);
    NX_TEST_END();
}
