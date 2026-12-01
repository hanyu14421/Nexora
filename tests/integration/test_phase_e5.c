#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/activation/socket.h"
#include "nexora/service/manager.h"
#include "nexora/service/target.h"

static void test_socket_dependency_parse(void)
{
    char dir[256];
    nx_socket_unit unit;
    nx_unit_diag diag;

    NX_REQUIRE(nx_tmp_make(dir, sizeof(dir), "e5sockdep"));
    NX_REQUIRE(nx_tmp_write(dir, "api.socket",
                            "[Unit]\nDescription=API socket\n"
                            "Requires=network.target db.socket\n"
                            "Wants=metrics.service cache.socket\n"
                            "After=network.target\n"
                            "[Socket]\nListenStream=127.0.0.1:0\n"));
    {
        char path[512];
        (void)snprintf(path, sizeof(path), "%s/api.socket", dir);
        NX_REQUIRE_INT(nx_socket_unit_parse_file(path, &unit, &diag), NX_OK);
    }
    NX_CHECK_INT(unit.requires_count, 2);
    NX_CHECK_STR(unit.requires[0], "network.target");
    NX_CHECK_STR(unit.requires[1], "db.socket");
    NX_CHECK_INT(unit.wants_count, 2);
    NX_CHECK_STR(unit.wants[0], "metrics");
    NX_CHECK_STR(unit.wants[1], "cache.socket");
    NX_CHECK_INT(unit.after_count, 1);
    NX_CHECK_STR(unit.after[0], "network.target");
}

static void test_target_parse(void)
{
    char dir[256];
    nx_unit unit;
    nx_unit_diag diag;

    NX_REQUIRE(nx_tmp_make(dir, sizeof(dir), "e5target"));
    NX_REQUIRE(nx_tmp_write(dir, "multi-user.target",
                            "[Unit]\nDescription=Userspace target\n"
                            "Requires=db.service\nWants=api.service metrics.socket\n"
                            "After=db.service\n[Install]\nWantedBy=default.target\n"));
    {
        char path[512];
        (void)snprintf(path, sizeof(path), "%s/multi-user.target", dir);
        NX_REQUIRE_INT(nx_target_parse_file(path, &unit, &diag), NX_OK);
    }
    NX_CHECK_STR(unit.name, "multi-user.target");
    NX_CHECK_INT(unit.kind, NX_UNIT_KIND_GROUP);
    NX_CHECK_INT(unit.ready, NX_UNIT_READY_IMMEDIATE);
    NX_CHECK_INT(unit.requires_count, 1);
    NX_CHECK_STR(unit.requires[0], "db");
    NX_CHECK_INT(unit.wants_count, 2);
    NX_CHECK_STR(unit.wants[0], "api");
    NX_CHECK_STR(unit.wants[1], "metrics.socket");
}

static void test_socket_reload_transaction(void)
{
    char dir[256];
    nx_activation act;
    nx_unit_diag diag;
    const nx_socket_runtime *rt;
    int old_fd;
    uint64_t old_generation;
    char path[512];

    NX_REQUIRE(nx_tmp_make(dir, sizeof(dir), "e5reload"));
    NX_REQUIRE(nx_tmp_write(dir, "api.socket",
                            "[Unit]\nDescription=API\n[Socket]\n"
                            "ListenStream=127.0.0.1:0\nService=api\nBacklog=16\nAccept=yes\n"));
    nx_activation_init(&act);
    NX_REQUIRE_INT(nx_activation_load_dir(&act, dir, &diag), NX_OK);
    NX_REQUIRE_INT(nx_activation_prepare(&act), NX_OK);
    rt = nx_activation_find(&act, "api");
    NX_REQUIRE(rt != NULL);
    old_fd = rt->fd;
    old_generation = rt->generation;

    /* Unchanged snapshot: descriptor and endpoint identity are retained. */
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_OK);
    rt = nx_activation_find(&act, "api");
    NX_REQUIRE(rt != NULL);
    NX_CHECK_INT(rt->fd, old_fd);
    NX_CHECK_INT((long long)rt->generation, (long long)old_generation);

    /* Delivery-policy changes keep the listener and apply to the live fd. */
    NX_REQUIRE(nx_tmp_write(dir, "api.socket",
                            "[Unit]\nDescription=API v2\n[Socket]\n"
                            "ListenStream=127.0.0.1:0\nService=api\nBacklog=32\nAccept=yes\n"));
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_OK);
    rt = nx_activation_find(&act, "api");
    NX_REQUIRE(rt != NULL);
    NX_CHECK_INT(rt->fd, old_fd);
    NX_CHECK_INT((long long)rt->generation, (long long)old_generation);
    NX_CHECK_STR(rt->description, "API v2");
    NX_CHECK_INT(rt->state, NX_SOCKET_STATE_LISTENING);

    /* Accept=yes -> no must clear the inherited O_NONBLOCK on the same fd,
     * and switching back must set it again. */
    {
        int flags = fcntl(old_fd, F_GETFL);
        NX_REQUIRE(flags >= 0);
        NX_CHECK((flags & O_NONBLOCK) != 0);
    }
    NX_REQUIRE(nx_tmp_write(dir, "api.socket",
                            "[Unit]\nDescription=API v2\n[Socket]\n"
                            "ListenStream=127.0.0.1:0\nService=api\nBacklog=32\n"
                            "Accept=no\n"));
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_OK);
    rt = nx_activation_find(&act, "api");
    NX_REQUIRE(rt != NULL);
    NX_CHECK_INT(rt->fd, old_fd);
    NX_CHECK(!rt->accept);
    {
        int flags = fcntl(old_fd, F_GETFL);
        NX_REQUIRE(flags >= 0);
        NX_CHECK((flags & O_NONBLOCK) == 0);
    }
    NX_REQUIRE(nx_tmp_write(dir, "api.socket",
                            "[Unit]\nDescription=API v2\n[Socket]\n"
                            "ListenStream=127.0.0.1:0\nService=api\nBacklog=32\n"
                            "Accept=yes\n"));
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_OK);
    rt = nx_activation_find(&act, "api");
    NX_REQUIRE(rt != NULL);
    NX_CHECK(rt->accept);
    {
        int flags = fcntl(old_fd, F_GETFL);
        NX_REQUIRE(flags >= 0);
        NX_CHECK((flags & O_NONBLOCK) != 0);
    }

    /* A structural change on a retained address fails closed, not half-applied. */
    NX_REQUIRE(nx_tmp_write(dir, "api.socket",
                            "[Unit]\nDescription=API v2\n[Socket]\n"
                            "ListenStream=127.0.0.1:0\nService=api\nSocketMode=0600\n"));
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_ERR_IO);
    NX_CHECK(strstr(diag.message, "restart") != NULL);
    rt = nx_activation_find(&act, "api");
    NX_REQUIRE(rt != NULL);
    NX_CHECK_INT(rt->fd, old_fd);
    NX_CHECK_INT(rt->state, NX_SOCKET_STATE_LISTENING);

    /* A bind failure must keep the still-serving old listener. */
    old_fd = rt->fd;
    NX_REQUIRE(nx_tmp_write(dir, "api.socket",
                            "[Unit]\nDescription=API\n[Socket]\n"
                            "ListenStream=not-a-socket-address\nService=api\n"));
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_ERR_IO);
    rt = nx_activation_find(&act, "api");
    NX_REQUIRE(rt != NULL);
    NX_CHECK_INT(rt->fd, old_fd);
    NX_CHECK_INT(rt->state, NX_SOCKET_STATE_LISTENING);

    /* Removing the unit closes only its listener. */
    (void)snprintf(path, sizeof(path), "%s/api.socket", dir);
    NX_REQUIRE(unlink(path) == 0);
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_OK);
    NX_CHECK(nx_activation_find(&act, "api") == NULL);
    NX_CHECK(fcntl(old_fd, F_GETFD) == -1);
}

static size_t find_socket_path(const nx_activation *act, const char *path)
{
    size_t i;

    for (i = 0; i < act->socket_count; i++) {
        if (strcmp(act->sockets[i].unix_path, path) == 0) {
            return i;
        }
    }
    return NX_SOCKET_INDEX_NONE;
}

static const char *blocked_unlink;

static int failing_unlink(const char *path)
{
    if (blocked_unlink != NULL && strcmp(path, blocked_unlink) == 0) {
        errno = EACCES;
        return -1;
    }
    return unlink(path);
}

static void test_socket_reload_endpoint_reuse(void)
{
    char dir[256];
    char a_path[512];
    char b_path[512];
    char c_path[512];
    char body[2048];
    nx_activation act;
    nx_unit_diag diag;
    uint64_t b_generation;
    int a_fd;
    int b_fd;
    size_t index;

    NX_REQUIRE(nx_tmp_make(dir, sizeof(dir), "e5endpoint"));
    (void)snprintf(a_path, sizeof(a_path), "%s/a.sock", dir);
    (void)snprintf(b_path, sizeof(b_path), "%s/b.sock", dir);
    (void)snprintf(c_path, sizeof(c_path), "%s/c.sock", dir);
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s\nListenStream=%s\nService=app\n",
                   a_path, b_path);
    NX_REQUIRE(nx_tmp_write(dir, "multi.socket", body));
    nx_activation_init(&act);
    NX_REQUIRE_INT(nx_activation_load_dir(&act, dir, &diag), NX_OK);
    NX_REQUIRE_INT(nx_activation_prepare(&act), NX_OK);
    index = find_socket_path(&act, a_path);
    NX_REQUIRE(index != NX_SOCKET_INDEX_NONE);
    a_fd = act.sockets[index].fd;
    index = find_socket_path(&act, b_path);
    NX_REQUIRE(index != NX_SOCKET_INDEX_NONE);
    b_fd = act.sockets[index].fd;
    b_generation = act.sockets[index].generation;

    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s\nListenStream=%s\nService=app\n",
                   b_path, c_path);
    NX_REQUIRE(nx_tmp_write(dir, "multi.socket", body));
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_OK);
    NX_CHECK_INT(act.socket_count, 2);
    NX_CHECK_INT(fcntl(a_fd, F_GETFD), -1);
    index = find_socket_path(&act, b_path);
    NX_REQUIRE(index != NX_SOCKET_INDEX_NONE);
    NX_CHECK_INT(act.sockets[index].fd, b_fd);
    NX_CHECK_INT((long long)act.sockets[index].generation, (long long)b_generation);
    index = find_socket_path(&act, c_path);
    NX_REQUIRE(index != NX_SOCKET_INDEX_NONE);
    NX_CHECK(act.sockets[index].fd >= 0);
    NX_CHECK(act.sockets[index].generation > b_generation);
    NX_CHECK_INT(act.sockets[index].state, NX_SOCKET_STATE_LISTENING);
    nx_activation_close(&act);
}

static void test_socket_reload_keeps_cleanup_owner(void)
{
    char dir[256];
    char a_path[512];
    char b_path[512];
    char body[1024];
    nx_activation act;
    nx_unit_diag diag;
    size_t index;

    NX_REQUIRE(nx_tmp_make(dir, sizeof(dir), "e5cleanup"));
    (void)snprintf(a_path, sizeof(a_path), "%s/a.sock", dir);
    (void)snprintf(b_path, sizeof(b_path), "%s/b.sock", dir);
    (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nService=app\n", a_path);
    NX_REQUIRE(nx_tmp_write(dir, "cleanup.socket", body));
    nx_activation_init(&act);
    NX_REQUIRE_INT(nx_activation_load_dir(&act, dir, &diag), NX_OK);
    NX_REQUIRE_INT(nx_activation_prepare(&act), NX_OK);

    (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nService=app\n", b_path);
    NX_REQUIRE(nx_tmp_write(dir, "cleanup.socket", body));
    blocked_unlink = a_path;
    act.unlink_hook = failing_unlink;
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_ERR_IO);
    blocked_unlink = NULL;
    NX_CHECK_INT(act.socket_count, 1);
    index = find_socket_path(&act, a_path);
    NX_REQUIRE(index != NX_SOCKET_INDEX_NONE);
    NX_CHECK_INT(act.sockets[index].fd, -1);
    NX_CHECK(act.cleanup_pending);
    NX_CHECK(find_socket_path(&act, b_path) == NX_SOCKET_INDEX_NONE);

    act.unlink_hook = failing_unlink;
    blocked_unlink = a_path;
    NX_CHECK_INT(nx_activation_close(&act), NX_ERR_IO);
    NX_CHECK(act.cleanup_pending);
    act.unlink_hook = NULL;
    NX_CHECK_INT(nx_activation_close(&act), NX_OK);
    NX_CHECK(access(a_path, F_OK) != 0);
}

static void test_target_drives_prepared_dependencies(void)
{
    char dir[256];
    nx_manager mgr;
    nx_unit units[NX_UNIT_MAX];
    size_t count = 0;
    nx_unit_diag diag;
    nx_unit targets[NX_TARGET_MAX];
    size_t target_count = 0;

    NX_REQUIRE(nx_tmp_make(dir, sizeof(dir), "e5graph"));
    NX_REQUIRE(nx_tmp_write(dir, "child.service",
                            "[Unit]\nRequires=base.target\nAfter=base.target\n"
                            "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                            "TimeoutStopSec=2\n"));
    NX_REQUIRE(nx_tmp_write(dir, "dep.service",
                            "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                            "TimeoutStopSec=2\n"));
    NX_REQUIRE(nx_tmp_write(dir, "base.target",
                            "[Unit]\nWants=dep.service\nAfter=dep.service\n"));
    NX_REQUIRE_INT(nx_unit_load_dir(dir, units, NX_UNIT_MAX, &count, &diag), NX_OK);
    NX_REQUIRE_INT(nx_target_load_dir(dir, targets, NX_TARGET_MAX, &target_count, &diag),
                   NX_OK);
    nx_manager_init(&mgr);
    NX_REQUIRE_INT(nx_manager_load_dir(&mgr, dir, &diag), NX_OK);
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, targets, target_count, &diag),
                   NX_OK);
    NX_REQUIRE_INT(nx_manager_start(&mgr, "child"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "base.target"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "dep"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "child"), NX_SERVICE_RUNNING);
    (void)nx_manager_shutdown(&mgr);
}

static int log_lines(const char *path)
{
    FILE *f = fopen(path, "r");
    int lines = 0;
    int c;

    if (f == NULL) {
        return 0;
    }
    while ((c = fgetc(f)) != EOF) {
        if (c == '\n') {
            lines++;
        }
    }
    (void)fclose(f);
    return lines;
}

static int wait_lines(nx_manager *mgr, const char *path, int want, int ms)
{
    int waited = 0;

    while (waited < ms) {
        if (log_lines(path) >= want) {
            return log_lines(path);
        }
        (void)nx_manager_poll(mgr, 10);
        waited += 10;
    }
    return log_lines(path);
}

static void test_restart_propagates_requires(void)
{
    char dir[256];
    char log[512];
    char base_cmd[800];
    char child_cmd[800];
    nx_manager mgr;
    nx_unit_diag diag;

    NX_REQUIRE(nx_tmp_make(dir, sizeof(dir), "e5restart"));
    (void)snprintf(log, sizeof(log), "%s/starts.log", dir);
    (void)snprintf(base_cmd, sizeof(base_cmd),
                   "/bin/sh -c 'echo base >> %s; exec sleep 30'", log);
    (void)snprintf(child_cmd, sizeof(child_cmd),
                   "/bin/sh -c 'echo child >> %s; exec sleep 30'", log);
    {
        char text[1000];
        (void)snprintf(text, sizeof(text),
                       "[Service]\nType=simple\nExecStart=%s\nTimeoutStopSec=2\n", base_cmd);
        NX_REQUIRE(nx_tmp_write(dir, "base.service", text));
        (void)snprintf(text, sizeof(text),
                       "[Unit]\nRequires=base\nAfter=base\n"
                       "[Service]\nType=simple\nExecStart=%s\nTimeoutStopSec=2\n",
                       child_cmd);
        NX_REQUIRE(nx_tmp_write(dir, "child.service", text));
    }
    nx_manager_init(&mgr);
    NX_REQUIRE_INT(nx_manager_load_dir(&mgr, dir, &diag), NX_OK);
    NX_REQUIRE_INT(nx_manager_start(&mgr, "base"), NX_OK);
    NX_REQUIRE_INT(nx_manager_start(&mgr, "child"), NX_OK);
    NX_CHECK_INT(wait_lines(&mgr, log, 2, 2000), 2);
    NX_REQUIRE_INT(nx_manager_restart(&mgr, "base"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "base"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "child"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(wait_lines(&mgr, log, 4, 2000), 4);
    (void)nx_manager_shutdown(&mgr);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_socket_dependency_parse);
    NX_RUN(test_target_parse);
    NX_RUN(test_socket_reload_transaction);
    NX_RUN(test_socket_reload_endpoint_reuse);
    NX_RUN(test_socket_reload_keeps_cleanup_owner);
    NX_RUN(test_target_drives_prepared_dependencies);
    NX_RUN(test_restart_propagates_requires);
    NX_TEST_END();
}
