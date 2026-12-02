#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "../../src/service/manager_internal.h"
#include "../../src/service/process_internal.h"

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static pid_t read_pid(const char *path)
{
    unsigned i;

    for (i = 0; i < 400u; i++) {
        FILE *f = fopen(path, "r");
        if (f != NULL) {
            char buf[32];
            bool got = fgets(buf, sizeof(buf), f) != NULL;
            (void)fclose(f);
            if (got) {
                long pid = strtol(buf, NULL, 10);
                if (pid > 0) {
                    return (pid_t)pid;
                }
            }
        }
        sleep_ms(5);
    }
    return 0;
}

static bool pid_gone(pid_t pid, unsigned timeout_ms)
{
    unsigned i;

    if (pid <= 0) {
        return true;
    }
    for (i = 0; i < timeout_ms / 5u; i++) {
        if (kill(pid, 0) != 0 && errno == ESRCH) {
            return true;
        }
        sleep_ms(5);
    }
    return kill(pid, 0) != 0 && errno == ESRCH;
}

static bool drain_until(nx_manager *mgr, nx_service *svc, bool (*done)(nx_service *),
                        unsigned timeout_ms)
{
    unsigned i;

    for (i = 0; i < timeout_ms / 5u; i++) {
        (void)nx_manager_poll(mgr, 0);
        if (done(svc)) {
            return true;
        }
        sleep_ms(5);
    }
    return done(svc);
}

static bool not_running(nx_service *svc)
{
    nx_service_state state = nx_lifecycle_state(&svc->life);
    return state != NX_SERVICE_RUNNING && state != NX_SERVICE_STARTING &&
           state != NX_SERVICE_STOPPING;
}

static bool wait_lifecycle_settled(nx_manager *mgr, nx_service *a, nx_service *b,
                                   unsigned timeout_ms)
{
    unsigned i;
    unsigned stable = 0;

    for (i = 0; i < timeout_ms / 5u; i++) {
        (void)nx_manager_poll(mgr, 0);
        if (nx_mgr_jobs_active(mgr) == 0 && not_running(a) && not_running(b)) {
            if (++stable >= 5u) {
                return true;
            }
        } else {
            stable = 0;
        }
        sleep_ms(5);
    }
    return nx_mgr_jobs_active(mgr) == 0 && not_running(a) && not_running(b);
}

static bool no_proc(nx_service *svc)
{
    return !svc->has_proc && !svc->proc.active;
}

static void test_dependency_failure_rolls_back(void)
{
    char root[160];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *bad;
    nx_service *good;
    nx_service_state bad_state;
    nx_service_state good_state;
    size_t i;

    NX_REQUIRE(nx_tmp_make(root, sizeof(root), "lifecycle-rollback"));
    NX_REQUIRE(nx_tmp_write(root, "bad.service",
                            "[Service]\nType=simple\n"
                            "ExecStart=/bin/false\n"
                            "TimeoutStartSec=1\nTimeoutStopSec=1\nRestart=no\n"));
    NX_REQUIRE(nx_tmp_write(root, "good.service",
                            "[Unit]\nRequires=bad.service\nAfter=bad.service\n"
                            "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                            "TimeoutStartSec=1\nTimeoutStopSec=1\nRestart=no\n"));
    nx_manager_init(&mgr);
    NX_REQUIRE_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    bad = nx_manager_find(&mgr, "bad");
    good = nx_manager_find(&mgr, "good");
    NX_REQUIRE(bad != NULL && good != NULL);

    (void)nx_manager_start(&mgr, "good");
    NX_CHECK(wait_lifecycle_settled(&mgr, good, bad, 3000u));
    bad_state = nx_manager_state(&mgr, "bad");
    good_state = nx_manager_state(&mgr, "good");
    NX_CHECK(bad_state != NX_SERVICE_RUNNING);
    NX_CHECK(good_state != NX_SERVICE_RUNNING);
    NX_CHECK(no_proc(bad));
    NX_CHECK(no_proc(good));
    NX_CHECK_INT(nx_mgr_jobs_active(&mgr), 0);
    for (i = 0; i < NX_START_REQUEST_MAX; i++) {
        NX_CHECK(!mgr.start_requests[i].active);
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_start_plan_failure_is_atomic(void)
{
    char root[160];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *orphan;

    NX_REQUIRE(nx_tmp_make(root, sizeof(root), "lifecycle-plan"));
    NX_REQUIRE(nx_tmp_write(root, "orphan.service",
                            "[Unit]\nRequires=missing.service\n"
                            "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                            "TimeoutStartSec=1\nTimeoutStopSec=1\nRestart=no\n"));
    nx_manager_init(&mgr);
    NX_REQUIRE_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    orphan = nx_manager_find(&mgr, "orphan");
    NX_REQUIRE(orphan != NULL);
    NX_CHECK(nx_manager_start(&mgr, "orphan") != NX_OK);
    NX_CHECK(no_proc(orphan));
    NX_CHECK_INT(nx_manager_state(&mgr, "orphan"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_mgr_jobs_active(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_abnormal_exit_updates_state(void)
{
    char root[160];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    pid_t pid;

    NX_REQUIRE(nx_tmp_make(root, sizeof(root), "lifecycle-exit"));
    NX_REQUIRE(nx_tmp_write(root, "flake.service",
                            "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                            "TimeoutStartSec=1\nTimeoutStopSec=1\nRestart=no\n"));
    nx_manager_init(&mgr);
    NX_REQUIRE_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    svc = nx_manager_find(&mgr, "flake");
    NX_REQUIRE(svc != NULL);
    NX_REQUIRE_INT(nx_manager_start(&mgr, "flake"), NX_OK);
    NX_REQUIRE(svc->has_proc);
    pid = svc->proc.pid;
    NX_REQUIRE(pid > 0);
    NX_REQUIRE_INT(kill(pid, SIGKILL), 0);
    NX_CHECK(drain_until(&mgr, svc, no_proc, 2000u));
    NX_CHECK(svc->proc.reaped);
    NX_CHECK_INT(svc->proc.signal, SIGKILL);
    NX_CHECK_INT(nx_manager_state(&mgr, "flake"), NX_SERVICE_FAILED);
    NX_CHECK(pid_gone(pid, 1000u));
    NX_CHECK_INT(nx_mgr_jobs_active(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_shutdown_reaps_live_child(void)
{
    char root[160];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    pid_t pid;

    NX_REQUIRE(nx_tmp_make(root, sizeof(root), "lifecycle-shutdown"));
    NX_REQUIRE(nx_tmp_write(root, "live.service",
                            "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                            "TimeoutStartSec=1\nTimeoutStopSec=1\nRestart=no\n"));
    nx_manager_init(&mgr);
    NX_REQUIRE_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    svc = nx_manager_find(&mgr, "live");
    NX_REQUIRE(svc != NULL);
    NX_REQUIRE_INT(nx_manager_start(&mgr, "live"), NX_OK);
    NX_REQUIRE(svc->has_proc);
    pid = svc->proc.pid;
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    NX_CHECK(!svc->has_proc);
    NX_CHECK(svc->proc.reaped);
    NX_CHECK_INT(nx_manager_state(&mgr, "live"), NX_SERVICE_STOPPED);
    NX_CHECK(pid_gone(pid, 1000u));
    NX_CHECK_INT(nx_mgr_jobs_active(&mgr), 0);
}

static void test_stop_cleans_process_tree(void)
{
    char root[160];
    char script[320];
    char unit[1024];
    char child_path[320];
    char grand_path[320];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    pid_t leader;
    pid_t child;
    pid_t grand;
    FILE *f;

    NX_REQUIRE(nx_tmp_make(root, sizeof(root), "lifecycle-tree"));
    (void)snprintf(script, sizeof(script), "%s/tree.sh", root);
    f = fopen(script, "w");
    NX_REQUIRE(f != NULL);
    NX_REQUIRE(fprintf(f,
                       "#!/bin/sh\n"
                       "sh -c 'sleep 30 & echo $! > \"$1/grandchild.pid\"; wait' sh \"$1\" &\n"
                       "echo $! > \"$1/child.pid\"\n"
                       "wait\n") > 0);
    NX_REQUIRE(fclose(f) == 0);
    NX_REQUIRE_INT(chmod(script, 0700), 0);
    (void)snprintf(child_path, sizeof(child_path), "%s/child.pid", root);
    (void)snprintf(grand_path, sizeof(grand_path), "%s/grandchild.pid", root);
    (void)snprintf(unit, sizeof(unit),
                   "[Service]\nType=simple\nExecStart=/bin/sh %s %s\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=1\nRestart=no\n",
                   script, root);
    NX_REQUIRE(nx_tmp_write(root, "tree.service", unit));
    nx_manager_init(&mgr);
    NX_REQUIRE_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    svc = nx_manager_find(&mgr, "tree");
    NX_REQUIRE(svc != NULL);
    NX_REQUIRE_INT(nx_manager_start(&mgr, "tree"), NX_OK);
    NX_REQUIRE(svc->has_proc);
    leader = svc->proc.pid;
    child = read_pid(child_path);
    grand = read_pid(grand_path);
    NX_REQUIRE(leader > 0 && child > 0 && grand > 0);
    NX_CHECK_INT(kill(child, 0), 0);
    NX_CHECK_INT(kill(grand, 0), 0);

    NX_CHECK_INT(nx_manager_stop(&mgr, "tree"), NX_OK);
    NX_CHECK(drain_until(&mgr, svc, no_proc, 2500u));
    NX_CHECK(svc->proc.reaped);
    NX_CHECK(pid_gone(leader, 1000u));
    NX_CHECK(pid_gone(child, 1500u));
    NX_CHECK(pid_gone(grand, 1500u));
    NX_CHECK_INT(kill(-leader, 0), -1);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void test_restart_does_not_reuse_lifecycle(void)
{
    char root[160];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    pid_t first;
    pid_t second;
    uint64_t first_seq;

    NX_REQUIRE(nx_tmp_make(root, sizeof(root), "lifecycle-reuse"));
    NX_REQUIRE(nx_tmp_write(root, "cycle.service",
                            "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                            "TimeoutStartSec=1\nTimeoutStopSec=1\nRestart=no\n"));
    nx_manager_init(&mgr);
    NX_REQUIRE_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    svc = nx_manager_find(&mgr, "cycle");
    NX_REQUIRE(svc != NULL);

    NX_REQUIRE_INT(nx_manager_start(&mgr, "cycle"), NX_OK);
    NX_REQUIRE(svc->has_proc);
    first = svc->proc.pid;
    first_seq = svc->transition_seq;
    NX_REQUIRE_INT(nx_manager_stop(&mgr, "cycle"), NX_OK);
    NX_REQUIRE(drain_until(&mgr, svc, no_proc, 2000u));
    NX_CHECK(!svc->has_proc);
    NX_CHECK(svc->proc.reaped);

    NX_REQUIRE_INT(nx_manager_start(&mgr, "cycle"), NX_OK);
    NX_REQUIRE(svc->has_proc);
    second = svc->proc.pid;
    NX_CHECK(second > 0);
    NX_CHECK(second != first);
    NX_CHECK(svc->transition_seq > first_seq);
    NX_CHECK_INT(nx_manager_stop(&mgr, "cycle"), NX_OK);
    NX_CHECK(drain_until(&mgr, svc, no_proc, 2000u));
    NX_CHECK(svc->proc.reaped);
    NX_CHECK_INT(nx_manager_state(&mgr, "cycle"), NX_SERVICE_STOPPED);
    NX_CHECK(pid_gone(first, 1000u));
    NX_CHECK(pid_gone(second, 1000u));
    NX_CHECK_INT(nx_mgr_jobs_active(&mgr), 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    nx_proc_set_cgroup_root("");
    NX_RUN(test_dependency_failure_rolls_back);
    NX_RUN(test_start_plan_failure_is_atomic);
    NX_RUN(test_abnormal_exit_updates_state);
    NX_RUN(test_shutdown_reaps_live_child);
    NX_RUN(test_stop_cleans_process_tree);
    NX_RUN(test_restart_does_not_reuse_lifecycle);
    NX_TEST_END();
}
