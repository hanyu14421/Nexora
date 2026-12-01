#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <grp.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/activation/socket.h"

static bool load_unit(const char *root, const char *text, nx_socket_unit *unit)
{
    char path[384];
    nx_unit_diag diag;

    if (nx_tmp_write(root, "opts.socket", text) == 0) {
        return false;
    }
    (void)snprintf(path, sizeof(path), "%s/opts.socket", root);
    return nx_socket_unit_parse_file(path, unit, &diag) == NX_OK;
}

static bool prepare(nx_activation *act, const nx_socket_unit *unit)
{
    nx_activation_init(act);
    act->units[0] = *unit;
    act->unit_count = 1;
    return nx_activation_prepare(act) == NX_OK;
}

static void nx_test_inet_options(void)
{
    static const char *text =
        "[Socket]\n"
        "ListenStream=127.0.0.1:0\n"
        "Accept=yes\n"
        "ReusePort=yes\n"
        "KeepAlive=yes\n"
        "KeepAliveTimeSec=30\n"
        "KeepAliveIntervalSec=5\n"
        "KeepAliveCount=4\n"
        "NoDelay=yes\n"
        "ReceiveBuffer=65536\n"
        "SendBuffer=65536\n"
        "Priority=6\n"
        "IPTOS=16\n"
        "IPTTL=64\n"
        "DeferAcceptSec=10\n";
    char root[256];
    nx_socket_unit unit;
    nx_activation act;
    int fd;
    int value = 0;
    socklen_t len = sizeof(value);

    if (!nx_tmp_make(root, sizeof(root), "sockopts")) {
        NX_CHECK(false);
        return;
    }
    NX_REQUIRE(load_unit(root, text, &unit));
    NX_REQUIRE(prepare(&act, &unit));
    fd = act.sockets[0].fd;

    NX_CHECK(getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &value, &len) == 0 && value >= 65536);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &value, &len) == 0 && value >= 65536);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &value, &len) == 0 && value != 0);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &value, &len) == 0 && value != 0);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, SOL_SOCKET, SO_PRIORITY, &value, &len) == 0 && value == 6);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, IPPROTO_IP, IP_TOS, &value, &len) == 0 && value == 16);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, IPPROTO_IP, IP_TTL, &value, &len) == 0 && value == 64);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &value, &len) == 0 && value != 0);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &value, &len) == 0 && value == 30);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &value, &len) == 0 && value == 5);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &value, &len) == 0 && value == 4);
    len = sizeof(value);
    NX_CHECK(getsockopt(fd, IPPROTO_TCP, TCP_DEFER_ACCEPT, &value, &len) == 0 && value != 0);
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
}

static void nx_test_unix_owner(void)
{
    char root[256];
    char path[384];
    char text[2048];
    char link1[384];
    char link2[384];
    char user[64];
    char group[64];
    struct passwd *pw = getpwuid(getuid());
    struct group *gr = getgrgid(getgid());
    nx_socket_unit unit;
    nx_activation act;
    struct stat st;

    if (pw == NULL || gr == NULL) {
        NX_SKIP("no passwd/group entry for current uid/gid");
        return;
    }
    if (!nx_tmp_make(root, sizeof(root), "sockowner")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(path, sizeof(path), "%s/app.sock", root);
    (void)snprintf(link1, sizeof(link1), "%s/app.link", root);
    (void)snprintf(link2, sizeof(link2), "%s/app2.link", root);
    (void)snprintf(user, sizeof(user), "%s", pw->pw_name);
    (void)snprintf(group, sizeof(group), "%s", gr->gr_name);
    (void)snprintf(text, sizeof(text),
                   "[Socket]\nListenStream=%s\nSocketUser=%s\nSocketGroup=%s\n"
                   "PassCredentials=yes\nPassSecurity=yes\n"
                   "Symlinks=%s %s\n", path, user, group, link1, link2);
    NX_REQUIRE(load_unit(root, text, &unit));
    NX_REQUIRE(prepare(&act, &unit));
    NX_CHECK(lstat(path, &st) == 0);
    NX_CHECK_INT((int)st.st_uid, (int)getuid());
    NX_CHECK_INT((int)st.st_gid, (int)getgid());
    NX_CHECK(lstat(link1, &st) == 0 && S_ISLNK(st.st_mode));
    NX_CHECK(lstat(link2, &st) == 0 && S_ISLNK(st.st_mode));
    {
        int value = 0;
        socklen_t len = sizeof(value);

        NX_CHECK(getsockopt(act.sockets[0].fd, SOL_SOCKET, SO_PASSCRED, &value, &len) == 0 &&
                 value != 0);
    }
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access(link1, F_OK) != 0);
    NX_CHECK(access(link2, F_OK) != 0);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_inet_options);
    NX_RUN(nx_test_unix_owner);
    NX_TEST_END();
}
