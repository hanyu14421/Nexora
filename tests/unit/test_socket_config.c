#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include "nexora/activation/socket.h"

#include <linux/netlink.h>

static int parse_socket_text(const char *name, const char *text, nx_socket_unit *unit,
                             nx_unit_diag *diag)
{
    char dir[256];
    char file[96];
    char path[512];

    if (!nx_tmp_make(dir, sizeof(dir), "sockcfg")) {
        return 0;
    }
    (void)snprintf(file, sizeof(file), "%s.socket", name);
    if (!nx_tmp_write(dir, file, text)) {
        return 0;
    }
    (void)snprintf(path, sizeof(path), "%s/%s", dir, file);
    return nx_socket_unit_parse_file(path, unit, diag) == NX_OK;
}

static void nx_test_good_socket_unit(void)
{
    static const char *text =
        "[Unit]\n"
        "Description=Test socket\n"
        "[Socket]\n"
        "ListenStream=127.0.0.1:0\n"
        "ListenDatagram=/tmp/nexora-test.sock\n"
        "Backlog=16\n"
        "SocketMode=0600\n"
        "Service=echo\n"
        "Accept=no\n";
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_socket_text("web", text, &unit, &diag));
    NX_CHECK_STR(unit.name, "web");
    NX_CHECK_STR(unit.description, "Test socket");
    NX_CHECK_STR(unit.service, "echo");
    NX_CHECK_INT(unit.endpoint_count, 2);
    NX_CHECK_INT(unit.endpoints[0].source, NX_SOCKET_SOURCE_BIND);
    NX_CHECK_INT(unit.endpoints[0].kind, NX_SOCKET_KIND_STREAM);
    NX_CHECK_STR(unit.endpoints[0].address, "127.0.0.1:0");
    NX_CHECK_INT(unit.endpoints[1].kind, NX_SOCKET_KIND_DATAGRAM);
    NX_CHECK_STR(unit.endpoints[1].address, "/tmp/nexora-test.sock");
    NX_CHECK_INT(unit.backlog, 16);
    NX_CHECK(unit.mode_set);
    NX_CHECK_INT(unit.mode, 0600);
    NX_CHECK(!unit.accept);
    NX_CHECK_INT(unit.layout, NX_FD_LAYOUT_SYSTEMD);
    NX_CHECK_INT(unit.max_connections, 8);
    NX_CHECK_STR(unit.fd_name, "web");
    NX_CHECK(!unit.reuse_port && !unit.keep_alive && !unit.no_delay);
    NX_CHECK(!unit.free_bind && !unit.broadcast);
    NX_CHECK_INT(unit.ipv6_only, 0);
}


static void nx_test_exec_hooks(void)
{
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_socket_text("hooks",
                               "[Socket]\nListenStream=127.0.0.1:0\n"
                               "ExecStartPre=/bin/true\n"
                               "ExecStartPre=-/bin/false\n"
                               "ExecStartPost=/bin/echo start\n"
                               "ExecStopPre=/bin/echo pre-stop\n"
                               "ExecStopPost=/bin/echo post-stop\n", &unit, &diag));
    NX_CHECK_INT(unit.exec_command_count[NX_SOCKET_EXEC_START_PRE], 2);
    NX_CHECK_STR(unit.exec_commands[NX_SOCKET_EXEC_START_PRE][0], "/bin/true");
    NX_CHECK_STR(unit.exec_commands[NX_SOCKET_EXEC_START_PRE][1], "-/bin/false");
    NX_CHECK_INT(unit.exec_command_count[NX_SOCKET_EXEC_START_POST], 1);
    NX_CHECK_INT(unit.exec_command_count[NX_SOCKET_EXEC_STOP_PRE], 1);
    NX_CHECK_INT(unit.exec_command_count[NX_SOCKET_EXEC_STOP_POST], 1);
    NX_CHECK_STR(unit.exec_commands[NX_SOCKET_EXEC_START_POST][0], "/bin/echo start");
    NX_CHECK_STR(unit.exec_commands[NX_SOCKET_EXEC_STOP_POST][0], "/bin/echo post-stop");

    NX_CHECK(!parse_socket_text("too-many",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "ExecStartPre=/bin/true\nExecStartPre=/bin/true\n"
                                "ExecStartPre=/bin/true\nExecStartPre=/bin/true\n"
                                "ExecStartPre=/bin/true\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "too many Exec commands") != NULL);
}

static void nx_test_socket_options(void)
{
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_socket_text("opts",
                               "[Socket]\nListenStream=127.0.0.1:0\n"
                               "BindToDevice=lo\nReceiveBuffer=65536\nSendBuffer=131072\n"
                               "Priority=6\nIPTOS=16\nIPTTL=64\nMark=42\n"
                               "KeepAlive=yes\nKeepAliveTimeSec=30\n"
                               "KeepAliveIntervalSec=5\nKeepAliveCount=4\n"
                               "DeferAcceptSec=10\nAccept=yes\n"
                               "MaxConnectionsPerSource=2\n"
                               "TriggerLimitIntervalSec=3\nTriggerLimitBurst=4\n"
                               "DirectoryMode=0700\n"
                               "TimeoutStartSec=2\nTimeoutStopSec=1\n", &unit, &diag));
    NX_CHECK_STR(unit.bind_to_device, "lo");
    NX_CHECK_INT(unit.receive_buffer, 65536);
    NX_CHECK_INT(unit.send_buffer, 131072);
    NX_CHECK_INT(unit.priority, 6);
    NX_CHECK_INT(unit.ip_tos, 16);
    NX_CHECK_INT(unit.ip_ttl, 64);
    NX_CHECK_INT(unit.mark, 42);
    NX_CHECK_INT(unit.keep_alive_time_sec, 30);
    NX_CHECK_INT(unit.keep_alive_interval_sec, 5);
    NX_CHECK_INT(unit.keep_alive_count, 4);
    NX_CHECK(unit.defer_accept_set);
    NX_CHECK_INT(unit.defer_accept_sec, 10);
    NX_CHECK_INT(unit.max_connections_per_source, 2);
    NX_CHECK_INT(unit.trigger_limit_interval_sec, 3);
    NX_CHECK_INT(unit.trigger_limit_burst, 4);
    NX_CHECK_INT(unit.directory_mode, 0700);
    NX_CHECK(unit.directory_mode_set);
    NX_CHECK(unit.timeout_start_set);
    NX_CHECK_INT(unit.timeout_start_sec, 2);
    NX_CHECK(unit.timeout_stop_set);
    NX_CHECK_INT(unit.timeout_stop_sec, 1);
    NX_CHECK(parse_socket_text("unixopts",
                               "[Socket]\nListenStream=/tmp/nexora-owner.sock\n"
                               "SocketUser=root\nSocketGroup=root\n"
                               "PassCredentials=yes\nPassSecurity=yes\n", &unit, &diag));
    NX_CHECK_STR(unit.socket_user, "root");
    NX_CHECK_STR(unit.socket_group, "root");
    NX_CHECK(unit.pass_credentials);
    NX_CHECK(unit.pass_security);
    NX_CHECK(parse_socket_text("symlinks",
                               "[Socket]\nListenStream=/tmp/nexora-link.sock\n"
                               "Symlinks=/tmp/nexora-a.link /tmp/nexora-b.link\n",
                               &unit, &diag));
    NX_CHECK_INT(unit.symlink_count, 2);
    NX_CHECK_STR(unit.symlinks[0], "/tmp/nexora-a.link");
    NX_CHECK_STR(unit.symlinks[1], "/tmp/nexora-b.link");
    NX_CHECK(!parse_socket_text("symlinkdup",
                                "[Socket]\nListenStream=/tmp/nexora-link.sock\n"
                                "Symlinks=/tmp/a /tmp/a\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duplicate Symlinks") != NULL);
    NX_CHECK(!parse_socket_text("symlinkrel",
                                "[Socket]\nListenStream=/tmp/nexora-link.sock\n"
                                "Symlinks=relative.link\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "requires absolute paths") != NULL);
    NX_CHECK(!parse_socket_text("passbad",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "PassCredentials=yes\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "require a Unix path") != NULL);
    NX_CHECK(!parse_socket_text("userbad",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "SocketUser=root\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "require a Unix path") != NULL);

    NX_CHECK(!parse_socket_text("dupopt",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "ReceiveBuffer=1024\nReceiveBuffer=2048\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duplicate ReceiveBuffer") != NULL);

    NX_CHECK(!parse_socket_text("keepbad",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "KeepAliveTimeSec=30\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "require KeepAlive=yes") != NULL);

    NX_CHECK(!parse_socket_text("deferbad",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "DeferAcceptSec=5\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "requires Accept=yes") != NULL);

    NX_CHECK(!parse_socket_text("sourcebad",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "MaxConnectionsPerSource=2\n"
                               "TriggerLimitIntervalSec=3\nTriggerLimitBurst=4\n"
                               "DirectoryMode=0700\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "MaxConnectionsPerSource= requires")
            != NULL);

    NX_CHECK(!parse_socket_text("triggerbad",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "TriggerLimitBurst=0\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "TriggerLimitBurst") != NULL);

    NX_CHECK(!parse_socket_text("timeoutbad",
                                "[Socket]\nListenStream=127.0.0.1:0\n"
                                "TimeoutStartSec=0\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "TimeoutStartSec") != NULL);
}
static void nx_test_accept_and_socket_options(void)
{
    static const char *text =
        "[Socket]\n"
        "ListenStream=[::1]:0\n"
        "Accept=yes\n"
        "MaxConnections=4\n"
        "Handoff=s6\n"
        "FileDescriptorName=connection\n"
        "ReusePort=yes\n"
        "KeepAlive=yes\n"
        "NoDelay=yes\n"
        "FreeBind=yes\n"
        "BindIPv6Only=ipv6-only\n"
        "Service=echo\n";
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_socket_text("accept", text, &unit, &diag));
    NX_CHECK(unit.accept);
    NX_CHECK_INT(unit.layout, NX_FD_LAYOUT_S6);
    NX_CHECK_INT(unit.max_connections, 4);
    NX_CHECK_STR(unit.fd_name, "connection");
    NX_CHECK(unit.reuse_port && unit.keep_alive && unit.no_delay && unit.free_bind);
    NX_CHECK_INT(unit.ipv6_only, 1);
    NX_CHECK_STR(unit.endpoints[0].address, "[::1]:0");

    NX_CHECK(parse_socket_text("bcast",
        "[Socket]\nListenDatagram=127.0.0.1:0\nBroadcast=yes\n", &unit, &diag));
    NX_CHECK(unit.broadcast);
}

static void nx_test_fdholder_and_log_options(void)
{
    nx_socket_unit unit;
    nx_unit_diag diag;
    NX_CHECK(parse_socket_text("held",
                               "[Socket]\nFdHolder=/run/nx/fdholder\nFdHolderId=main\n"
                               "Accept=yes\nService=tmpl@\nLogDirectory=/tmp/nx-logs\n",
                               &unit, &diag));
    NX_CHECK_INT(unit.endpoint_count, 1);
    NX_CHECK_INT(unit.endpoints[0].source, NX_SOCKET_SOURCE_FDHOLDER);
    NX_CHECK_STR(unit.endpoints[0].provider, "/run/nx/fdholder");
    NX_CHECK_STR(unit.endpoints[0].provider_id, "main");
    NX_CHECK_STR(unit.log_dir, "/tmp/nx-logs");
    NX_CHECK(unit.accept);
    NX_CHECK_STR(unit.service, "tmpl@");
    NX_CHECK(!parse_socket_text("bad-fd1", "[Socket]\nFdHolder=/run/x\n", &unit, &diag));
    NX_CHECK(parse_socket_text("mixed", "[Socket]\nFdHolder=/run/x\nFdHolderId=i\n"
                               "ListenStream=127.0.0.1:0\n", &unit, &diag));
    NX_CHECK_INT(unit.endpoint_count, 2);
    NX_CHECK_INT(unit.endpoints[0].source, NX_SOCKET_SOURCE_BIND);
    NX_CHECK_INT(unit.endpoints[1].source, NX_SOCKET_SOURCE_FDHOLDER);
    NX_CHECK(!parse_socket_text("bad-log", "[Socket]\nListenStream=127.0.0.1:0\n"
                                "LogDirectory=relative\n", &unit, &diag));
}

static void nx_test_defaults_and_name(void)
{
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_socket_text("defaults", "[Socket]\nListenStream=8080\n", &unit, &diag));
    NX_CHECK_STR(unit.service, "defaults");
    NX_CHECK_INT(unit.backlog, 128);
    NX_CHECK_INT(unit.mode, 0660);
    NX_CHECK(!unit.mode_set);
}

static void nx_test_rejections(void)
{
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_socket_text("fifo", "[Socket]\nListenFIFO=/tmp/nx-fifo\n", &unit, &diag));
    NX_CHECK_INT(unit.endpoints[0].kind, NX_SOCKET_KIND_FIFO);
    NX_CHECK(parse_socket_text("seq", "[Socket]\nListenSequentialPacket=/tmp/nx-seq\n",
                               &unit, &diag));
    NX_CHECK_INT(unit.endpoints[0].kind, NX_SOCKET_KIND_SEQPACKET);
    NX_CHECK(parse_socket_text("nl", "[Socket]\nListenNetlink=usersock 0\n", &unit, &diag));
    NX_CHECK_INT(unit.endpoints[0].kind, NX_SOCKET_KIND_NETLINK);
    NX_CHECK_INT(unit.endpoints[0].netlink_family, NETLINK_USERSOCK);
    NX_CHECK_INT(unit.endpoints[0].netlink_groups, 0);
    NX_CHECK(parse_socket_text("special", "[Socket]\nListenSpecial=/dev/null\n", &unit,
                               &diag));
    NX_CHECK_INT(unit.endpoints[0].kind, NX_SOCKET_KIND_SPECIAL);
    NX_CHECK(!parse_socket_text("bad-nl", "[Socket]\nListenNetlink=nope 0\n", &unit, &diag));
    NX_CHECK(!parse_socket_text("bad-special", "[Socket]\nListenSpecial=relative\n", &unit,
                                &diag));
    NX_CHECK(!parse_socket_text("bad-fifo", "[Socket]\nListenFIFO=relative\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "absolute path") != NULL);

    NX_CHECK(!parse_socket_text("bad2", "[Socket]\nListenDatagram=127.0.0.1:0\nAccept=yes\n",
                                &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "Accept=yes is only valid") != NULL);

    NX_CHECK(!parse_socket_text("bad3", "[Socket]\nListenStream=127.0.0.1:0\nService=a\nService=b\n",
                                &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duplicate Service") != NULL);

    NX_CHECK(!parse_socket_text("bad4", "[Socket]\nBacklog=16\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "needs ListenStream") != NULL);

    NX_CHECK(!parse_socket_text("bad5", "[Socket]\nListenStream=127.0.0.1:0\nSocketMode=0999\n",
                                &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "SocketMode") != NULL);

    NX_CHECK(!parse_socket_text("bad6", "[Install]\nWantedBy=x\n[Socket]\nListenStream=1\n",
                                &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "unsupported section") != NULL);

    NX_CHECK(!parse_socket_text("bad7",
        "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nMaxConnections=0\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "MaxConnections") != NULL);

    NX_CHECK(!parse_socket_text("bad8",
        "[Socket]\nListenStream=127.0.0.1:0\nAccept=yes\nHandoff=none\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "Handoff") != NULL);

    NX_CHECK(!parse_socket_text("bad9",
        "[Socket]\nListenStream=127.0.0.1:0\nHandoff=s6\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "requires Accept=yes") != NULL);

    NX_CHECK(!parse_socket_text("bad13",
        "[Socket]\nListenStream=127.0.0.1:0\nMaxConnections=2\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "requires Accept=yes") != NULL);

    NX_CHECK(!parse_socket_text("bad10",
        "[Socket]\nListenStream=127.0.0.1:0\nBroadcast=yes\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "requires ListenDatagram") != NULL);

    NX_CHECK(!parse_socket_text("bad11",
        "[Socket]\nListenStream=[::1]:0\nBindIPv6Only=ipv4-only\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "BindIPv6Only") != NULL);

}

static void nx_test_load_dir(void)
{
    char dir[256];
    nx_activation act;
    nx_unit_diag diag;

    if (!nx_tmp_make(dir, sizeof(dir), "sockdir")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "a.socket", "[Socket]\nListenStream=127.0.0.1:0\n"));
    NX_CHECK(nx_tmp_write(dir, "b.socket",
                          "[Socket]\nListenDatagram=127.0.0.1:0\nService=echo\nBacklog=8\n"));
    NX_CHECK(nx_tmp_write(dir, "ignored.service", "[Service]\nExecStart=/bin/true\n"));
    NX_CHECK_INT(nx_activation_load_dir(&act, dir, &diag), NX_OK);
    NX_CHECK_INT(act.unit_count, 2);
    {
        size_t i;
        int found_a = 0;
        int found_echo = 0;

        for (i = 0; i < act.unit_count; i++) {
            if (strcmp(act.units[i].service, "a") == 0) {
                found_a = 1;
            }
            if (strcmp(act.units[i].service, "echo") == 0) {
                found_echo = 1;
            }
        }
        NX_CHECK(found_a && found_echo);
    }
}

static void nx_test_shared_syntax_and_link(void)
{
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_CHECK(parse_socket_text("bom",
                               "\xEF\xBB\xBF[Socket]\r\nListenStream=127.0.0.1:0\r\n"
                               "Service=backend.service\r\n", &unit, &diag));
    NX_CHECK_STR(unit.service, "backend");

    NX_CHECK(!parse_socket_text("badkey", "[Socket]\nListenStream=127.0.0.1:0\n"
                                           "Bad Key=1\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "invalid directive name") != NULL);
    NX_CHECK_INT(diag.line, 3);

    NX_CHECK(!parse_socket_text("socklink", "[Socket]\nListenStream=127.0.0.1:0\n"
                                            "Service=other.socket\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "must name a .service unit") != NULL);

    NX_CHECK(!parse_socket_text("outsection", "ListenStream=127.0.0.1:0\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "outside a section") != NULL);
}

static void nx_test_empty_listen_address_rejected(void)
{
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_CHECK(!parse_socket_text("empty-stream", "[Socket]\nListenStream=\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "empty socket address") != NULL);
    NX_CHECK(!parse_socket_text("empty-dgram", "[Socket]\nListenDatagram=\n", &unit, &diag));
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "empty socket address") != NULL);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_empty_listen_address_rejected);
    NX_RUN(nx_test_good_socket_unit);
    NX_RUN(nx_test_exec_hooks);
    NX_RUN(nx_test_socket_options);
    NX_RUN(nx_test_defaults_and_name);
    NX_RUN(nx_test_accept_and_socket_options);
    NX_RUN(nx_test_fdholder_and_log_options);
    NX_RUN(nx_test_rejections);
    NX_RUN(nx_test_load_dir);
    NX_RUN(nx_test_shared_syntax_and_link);
    NX_TEST_END();
}
