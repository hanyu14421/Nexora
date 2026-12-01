#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <arpa/inet.h>
#include <limits.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "nexora/activation/socket.h"
#include "nexora/service/manager.h"

#ifndef NX_CONN_HELPER
#define NX_CONN_HELPER "/nonexistent"
#endif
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

static int tcp6_connect(unsigned port)
{
    int fd = socket(AF_INET6, SOCK_STREAM, 0);
    struct sockaddr_in6 sa;
    struct timeval tv = {2, 0};

    if (fd < 0) {
        return -1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons((unsigned short)port);
    sa.sin6_addr = in6addr_loopback;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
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

static const char *conn_helper(void)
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
                         "nx_test_conn_service") > 0 &&
                access(path, X_OK) == 0) {
                resolved = 1;
            }
        }
        if (!resolved) {
            (void)snprintf(path, sizeof(path), "%s", NX_CONN_HELPER);
            resolved = 1;
        }
    }
    return path;
}

static const char *echo_helper(void)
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

static int setup_units_exec(const char *root, const char *socket_name, const char *socket_text,
                            const char *exec_path, const char *log_env, const char *log_path)
{
    char service[1024];
    char file[96];

    (void)snprintf(service, sizeof(service),
                   "[Service]\nType=simple\nExecStart=%.900s\nTimeoutStopSec=2\n", exec_path);
    (void)snprintf(file, sizeof(file), "%s.service", socket_name);
    if (!nx_tmp_write(root, file, service)) {
        return 0;
    }
    (void)snprintf(file, sizeof(file), "%s.socket", socket_name);
    if (!nx_tmp_write(root, file, socket_text)) {
        return 0;
    }
    return setenv(log_env, log_path, 1) == 0;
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

static int wait_instances_zero(nx_manager *mgr)
{
    unsigned long deadline = now_ms() + 1000ul;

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

static nx_error start_request(nx_manager *mgr, nx_activation_request *req)
{
    return nx_manager_start_activation(mgr, req);
}

static void nx_test_accept_fd_is_cloexec(void)
{
    char root[256];
    nx_unit_diag diag;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;
    int flags;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "acceptcloexec"));
    NX_CHECK(nx_tmp_write(root, "accept.socket",
        "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\n"
        "MaxConnections=1\nService=accept\n"));

    nx_activation_init(&act);
    NX_CHECK_INT(nx_activation_load_dir(&act, root, &diag), NX_OK);
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);

    port = nx_activation_bound_port(&act, "accept");
    NX_CHECK(port != 0);
    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK(req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK_INT(req.fd_count, 1);

    flags = fcntl(req.fds[0], F_GETFD);
    NX_REQUIRE(flags >= 0);
    NX_CHECK((flags & FD_CLOEXEC) != 0);

    nx_activation_packet_close(&req);
    close(client);
    nx_activation_close(&act);
}

static void nx_test_accept_systemd_fd3(void)
{
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;

    if (!nx_tmp_make(root, sizeof(root), "acceptsys")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/conn.log", root);
    NX_CHECK(setup_units_exec(root, "accept",
        "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nHandoff=systemd\n"
        "MaxConnections=2\nFileDescriptorName=conn\nService=accept\n",
        conn_helper(), "NX_CONN_LOG", log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "accept");
    NX_CHECK(port != 0);
    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK(req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK(req.layout == NX_FD_LAYOUT_SYSTEMD);
    NX_CHECK_INT(req.max_handlers, 2);
    NX_CHECK_INT(req.fd_count, 1);
    NX_CHECK_STR(req.names[0], "conn");
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_OK);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 1);
    NX_CHECK(echo_roundtrip(client, "systemd"));
    close(client);
    NX_CHECK(wait_instances_zero(&mgr));
    NX_CHECK(log_contains(log, "style=fd3 fd=3"));
    NX_CHECK(log_contains(log, "listen_fds=1 names=conn"));

    /* The listener is manager-owned, so another connection starts a fresh
     * handler without restarting any service unit. */
    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_OK);
    NX_CHECK(echo_roundtrip(client, "again"));
    close(client);
    NX_CHECK(wait_instances_zero(&mgr));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_activation_close(&act);
}

static void nx_test_accept_s6_stdin(void)
{
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;

    if (!nx_tmp_make(root, sizeof(root), "accepts6")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/conn.log", root);
    NX_CHECK(setup_units_exec(root, "accepts6",
        "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nHandoff=s6\n"
        "MaxConnections=1\nService=accepts6\n", conn_helper(), "NX_CONN_LOG", log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "accepts6");
    client = tcp_connect(port);
    NX_REQUIRE(client >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK(req.layout == NX_FD_LAYOUT_S6);
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_OK);
    NX_CHECK(echo_roundtrip(client, "s6style"));
    close(client);
    NX_CHECK(wait_instances_zero(&mgr));
    NX_CHECK(log_contains(log, "style=stdin fd=0"));
    NX_CHECK(log_contains(log, "listen_fds= names="));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_activation_close(&act);
}

static void nx_test_accept_connection_limit(void)
{
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int first;
    int second;

    if (!nx_tmp_make(root, sizeof(root), "acceptlimit")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/conn.log", root);
    NX_CHECK(setup_units_exec(root, "limit",
        "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nMaxConnections=1\n"
        "Service=limit\n", conn_helper(), "NX_CONN_LOG", log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "limit");
    first = tcp_connect(port);
    second = tcp_connect(port);
    NX_REQUIRE(first >= 0 && second >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_OK);
    NX_CHECK(echo_roundtrip(first, "one"));
    /* At the handler limit the manager marks the listener as backpressured;
     * the second connection stays queued instead of being accepted and closed. */
    nx_activation_set_backpressure(&act, "limit", true);
    NX_CHECK_INT(nx_activation_wait(&act, 200, &req, &ready), NX_OK);
    NX_CHECK(!ready);
    NX_CHECK(wait_instances_zero(&mgr));
    nx_activation_set_backpressure(&act, "limit", false);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_OK);
    NX_CHECK(echo_roundtrip(second, "two"));
    close(first);
    close(second);
    NX_CHECK(wait_instances_zero(&mgr));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_activation_close(&act);
}


static void nx_test_two_accept_services_each_limit_one(void)
{
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port_one;
    unsigned port_two;
    int client_one;
    int client_two;

    if (!nx_tmp_make(root, sizeof(root), "accepttwo")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/conn.log", root);
    NX_CHECK(setup_units_exec(root, "one",
        "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nMaxConnections=1\nService=one\n",
        conn_helper(), "NX_CONN_LOG", log));
    NX_CHECK(setup_units_exec(root, "two",
        "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nMaxConnections=1\nService=two\n",
        conn_helper(), "NX_CONN_LOG", log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port_one = nx_activation_bound_port(&act, "one");
    port_two = nx_activation_bound_port(&act, "two");
    client_one = tcp_connect(port_one);
    client_two = tcp_connect(port_two);
    NX_REQUIRE(client_one >= 0 && client_two >= 0);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_OK);
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready && req.kind == NX_ACTIVATION_CONNECTION);
    NX_CHECK_INT(nx_manager_start_activation(&mgr, &req), NX_OK);
    NX_CHECK_INT(nx_manager_instance_count(&mgr), 2);
    NX_CHECK(echo_roundtrip(client_one, "one"));
    NX_CHECK(echo_roundtrip(client_two, "two"));
    close(client_one);
    close(client_two);
    NX_CHECK(wait_instances_zero(&mgr));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    nx_activation_close(&act);
}

static void nx_test_ipv6_listener(void)
{
    int probe;
    char root[256];
    char log[320];
    nx_manager mgr;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    unsigned port;
    int client;

    probe = socket(AF_INET6, SOCK_STREAM, 0);
    if (probe < 0) {
        (void)printf("[skip] IPv6 sockets are unavailable in this environment\n");
        return;
    }
    close(probe);
    if (!nx_tmp_make(root, sizeof(root), "ipv6act")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(log, sizeof(log), "%s/echo.log", root);
    NX_CHECK(setup_units_exec(root, "echo",
        "[Socket]\nListenStream=[::1]:0\nBindIPv6Only=ipv6-only\nService=echo\n",
        echo_helper(),
        "NX_ECHO_LOG", log));
    if (!prepare_all(&mgr, &act, root)) {
        NX_CHECK(false);
        return;
    }
    port = nx_activation_bound_port(&act, "echo");
    client = tcp6_connect(port);
    if (client < 0) {
        (void)printf("[skip] IPv6 loopback is unavailable in this environment\n");
        nx_activation_close(&act);
        NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
        return;
    }
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK_INT(start_request(&mgr, &req), NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_RUNNING, 1000), NX_OK);
    NX_CHECK(echo_roundtrip(client, "v6"));
    close(client);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "echo", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(log_contains(log, "family=10"));
    nx_activation_close(&act);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


static void nx_test_imported_fd_uses_unified_runtime(void)
{
    char dir[256];
    char file[96];
    char path[512];
    char sock_path[300];
    nx_socket_unit unit;
    nx_unit_diag diag;
    nx_activation act;
    nx_activation_request req;
    bool ready = false;
    int fd;

    NX_CHECK(nx_tmp_make(dir, sizeof(dir), "import-fd"));
    (void)snprintf(file, sizeof(file), "imported.socket");
    NX_CHECK(nx_tmp_write(dir, file, "[Socket]\nListenStream=127.0.0.1:0\nService=echo\n"));
    (void)snprintf(path, sizeof(path), "%s/%s", dir, file);
    NX_CHECK_INT(nx_socket_unit_parse_file(path, &unit, &diag), NX_OK);
    nx_activation_init(&act);
    NX_CHECK_INT(nx_activation_load_dir(&act, dir, &diag), NX_OK);

    (void)snprintf(sock_path, sizeof(sock_path), "%s/imported.sock", dir);
    NX_REQUIRE((fd = socket(AF_UNIX, SOCK_STREAM, 0)) >= 0);
    {
        struct sockaddr_un un;
        memset(&un, 0, sizeof(un));
        un.sun_family = AF_UNIX;
        (void)snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", sock_path);
        NX_REQUIRE(bind(fd, (struct sockaddr *)&un, sizeof(un)) == 0);
        NX_REQUIRE(listen(fd, 8) == 0);
    }
    NX_CHECK_INT(nx_activation_import_fd(&act, &unit, fd), NX_OK);
    NX_CHECK(act.socket_count == 1);
    NX_CHECK(act.sockets[0].source == NX_SOCKET_SOURCE_IMPORTED);
    NX_CHECK(!act.sockets[0].owns_path);
    NX_CHECK_INT(nx_activation_prepare(&act), NX_OK);
    NX_CHECK(act.socket_count == 2);
    NX_CHECK(act.sockets[1].source == NX_SOCKET_SOURCE_BIND);

    NX_REQUIRE((fd = socket(AF_UNIX, SOCK_STREAM, 0)) >= 0);
    {
        struct sockaddr_un un;
        memset(&un, 0, sizeof(un));
        un.sun_family = AF_UNIX;
        (void)snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", sock_path);
        NX_REQUIRE(connect(fd, (struct sockaddr *)&un, sizeof(un)) == 0);
    }
    NX_CHECK_INT(nx_activation_wait(&act, 1000, &req, &ready), NX_OK);
    NX_CHECK(ready);
    NX_CHECK(req.fd_count == 2);
    nx_activation_packet_close(&req);
    close(fd);
    nx_activation_close(&act);
    (void)unlink(sock_path);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_accept_fd_is_cloexec);
    NX_RUN(nx_test_accept_systemd_fd3);
    NX_RUN(nx_test_accept_s6_stdin);
    NX_RUN(nx_test_accept_connection_limit);
    NX_RUN(nx_test_two_accept_services_each_limit_one);
    NX_RUN(nx_test_imported_fd_uses_unified_runtime);
    NX_RUN(nx_test_ipv6_listener);
    NX_TEST_END();
}
