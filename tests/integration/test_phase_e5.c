#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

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
                            "ListenStream=127.0.0.1:0\nService=api\nBacklog=16\n"));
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

    /* Changed unit: a new listener is bound, then the old one is released. */
    NX_REQUIRE(nx_tmp_write(dir, "api.socket",
                            "[Unit]\nDescription=API\n[Socket]\n"
                            "ListenStream=127.0.0.1:0\nService=api\nBacklog=32\n"));
    NX_CHECK_INT(nx_activation_reload(&act, dir, &diag), NX_OK);
    rt = nx_activation_find(&act, "api");
    NX_REQUIRE(rt != NULL);
    NX_CHECK(rt->fd != old_fd);
    NX_CHECK_INT(rt->state, NX_SOCKET_STATE_LISTENING);
    NX_CHECK(fcntl(old_fd, F_GETFD) == -1);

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
    NX_RUN(test_target_drives_prepared_dependencies);
    NX_RUN(test_restart_propagates_requires);
    NX_TEST_END();
}
