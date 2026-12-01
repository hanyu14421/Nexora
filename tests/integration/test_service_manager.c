#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "nexora/service/process.h"
#include "../../src/service/manager_internal.h"

static int exists(const char *path)
{
    return access(path, F_OK) == 0;
}
static void sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int wait_file(const char *path, unsigned timeout_ms)
{
    uint64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        if (exists(path)) {
            return 1;
        }
        sleep_ms(10);
    }
    return exists(path);
}

static int load_one(nx_manager *mgr, const char *root, const char *name, const char *body,
                    nx_unit_diag *diag)
{
    nx_manager_init(mgr);
    char file[96];
    char text[1024];

    (void)snprintf(file, sizeof(file), "%s.service", name);
    (void)snprintf(text, sizeof(text), "%s", body);
    if (!nx_tmp_write(root, file, text)) {
        return 0;
    }
    return nx_manager_load_dir(mgr, root, diag) == NX_OK;
}

static bool service_reason_contains(const nx_service *svc, const char *needle)
{
    char reason[NX_LIFECYCLE_REASON_MAX];

    return nx_lifecycle_reason(&svc->life, reason, sizeof(reason)) &&
           strstr(reason, needle) != NULL;
}
static void nx_test_lifecycle(void)
{
    char root[256];
    char marker[320];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "life")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/started", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sh -c 'touch %s; exec sleep 30'\n"
                   "TimeoutStopSec=2\n",
                   marker);
    NX_CHECK(load_one(&mgr, root, "sleeper", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "sleeper"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "sleeper"), NX_SERVICE_RUNNING);
    NX_CHECK(nx_manager_find(&mgr, "sleeper")->has_proc);
    NX_CHECK(nx_manager_find(&mgr, "sleeper")->proc.pid > 0);
    NX_CHECK(wait_file(marker, 500));

    NX_CHECK_INT(nx_manager_restart(&mgr, "sleeper"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "sleeper"), NX_SERVICE_RUNNING);
    NX_CHECK(nx_manager_find(&mgr, "sleeper")->has_proc);

    NX_CHECK_INT(nx_manager_stop(&mgr, "sleeper"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "sleeper"), NX_SERVICE_STOPPED);
    NX_CHECK(!nx_manager_find(&mgr, "sleeper")->has_proc);
    NX_CHECK(exists(marker));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_clean_exit_becomes_stopped(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "cleanexit")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body), "[Service]\nType=simple\nExecStart=/bin/sh -c 'exit 0'\n");
    NX_CHECK(load_one(&mgr, root, "oneshotter", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "oneshotter"), NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "oneshotter", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK(!nx_manager_find(&mgr, "oneshotter")->has_proc);
    NX_CHECK_INT(nx_manager_find(&mgr, "oneshotter")->last_exit_code, 0);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_parallel_start_and_ordering(void)
{
    char root[256];
    char marker[320];
    char body[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;
    pid_t p1;
    pid_t p2;

    if (!nx_tmp_make(root, sizeof(root), "par")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/dep-started", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sh -c 'touch %s; exec sleep 30'\n",
                   marker);
    NX_CHECK(nx_tmp_write(root, "dep.service", body));
    (void)snprintf(body, sizeof(body),
                   "[Unit]\nRequires=dep\n[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'while [ ! -f %s ]; do sleep 0.05; done; exec sleep 30'\n",
                   marker);
    NX_CHECK(nx_tmp_write(root, "app.service", body));
    (void)snprintf(body, sizeof(body), "[Service]\nType=simple\nExecStart=/bin/sh -c 'exec sleep 30'\n");
    NX_CHECK(nx_tmp_write(root, "worker.service", body));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    if (nx_manager_count(&mgr) == 0) {
        return;
    }

    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "dep"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_RUNNING);
    NX_CHECK(wait_file(marker, 1000));
    NX_CHECK_INT(nx_manager_state(&mgr, "app"), NX_SERVICE_RUNNING);

    NX_CHECK_INT(nx_manager_start(&mgr, "worker"), NX_OK);
    p1 = nx_manager_find(&mgr, "worker")->proc.pid;
    p2 = nx_manager_find(&mgr, "dep")->proc.pid;
    NX_CHECK(p1 > 0 && p2 > 0 && p1 != p2);
    NX_CHECK_INT(nx_manager_state(&mgr, "worker"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_state(&mgr, "dep"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_dependency_failure_propagates(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;
    const nx_service *app;

    if (!nx_tmp_make(root, sizeof(root), "faildep")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body), "[Service]\nType=simple\nExecStart=/bin/sh -c 'exit 9'\n");
    NX_CHECK(nx_tmp_write(root, "bad.service", body));
    (void)snprintf(body, sizeof(body),
                   "[Unit]\nRequires=bad\n[Service]\nType=simple\nExecStart=/bin/sleep 30\n");
    NX_CHECK(nx_tmp_write(root, "app.service", body));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    if (nx_manager_count(&mgr) == 0) {
        return;
    }

    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "bad", NX_SERVICE_FAILED, 1000), NX_OK);
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "app", NX_SERVICE_FAILED, 1000), NX_OK);
    app = nx_manager_find_const(&mgr, "app");
    NX_CHECK(service_reason_contains(app, "required service failed"));
    NX_CHECK(!app->has_proc);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_missing_required_dependency(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "missingdep")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body),
                   "[Unit]\nRequires=ghost\n[Service]\nExecStart=/bin/sleep 30\n");
    NX_CHECK(nx_tmp_write(root, "needsghost.service", body));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "needsghost"), NX_ERR_NOT_FOUND);
    NX_CHECK(strstr(nx_manager_error_message(&mgr), "ghost") != NULL);
    {
        nx_service *svc = nx_manager_find(&mgr, "needsghost");
        NX_REQUIRE(svc != NULL);
        NX_CHECK(!svc->explicit_active);
        NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_STOPPED);
    }
}
static void nx_test_automatic_restart(void)
{
    char root[256];
    char flag[320];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "restart")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(flag, sizeof(flag), "%s/ran-once", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'if [ ! -f %s ]; then touch %s; exit 3; fi; exec sleep 30'\n"
                   "Restart=on-failure\nRestartSec=0\nStartLimitBurst=5\nStartLimitIntervalSec=10\n",
                   flag, flag);
    NX_CHECK(load_one(&mgr, root, "flaky", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "flaky"), NX_OK);
    NX_CHECK(wait_file(flag, 1000));
    for (i = 0; i < 100; i++) {
        const nx_service *svc = nx_manager_find_const(&mgr, "flaky");
        if (svc->restart_count >= 1 && nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
            break;
        }
        (void)nx_manager_poll(&mgr, 10);
    }
    NX_CHECK_INT(nx_manager_state(&mgr, "flaky"), NX_SERVICE_RUNNING);
    NX_CHECK(nx_manager_find(&mgr, "flaky")->restart_count >= 1);
    NX_CHECK_INT(nx_manager_stop(&mgr, "flaky"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_start_limit_stops_restarts(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "limit")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sh -c 'exit 4'\n"
                   "Restart=on-failure\nRestartSec=0\nStartLimitBurst=2\nStartLimitIntervalSec=10\n");
    NX_CHECK(load_one(&mgr, root, "boom", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "boom"), NX_OK);
    for (i = 0; i < 1000; i++) {
        const nx_service *svc = nx_manager_find_const(&mgr, "boom");
        if (svc->restart_count >= 3 &&
            nx_lifecycle_state(&svc->life) == NX_SERVICE_FAILED && !svc->restart_pending) {
            break;
        }
        (void)nx_manager_poll(&mgr, 10);
    }
    NX_CHECK_INT(nx_manager_state(&mgr, "boom"), NX_SERVICE_FAILED);
    NX_CHECK(nx_manager_find(&mgr, "boom")->restart_count >= 3);
    NX_CHECK(service_reason_contains(nx_manager_find(&mgr, "boom"), "start limit"));
    NX_CHECK_INT(nx_lifecycle_target(&nx_manager_find(&mgr, "boom")->life),
                 NX_TARGET_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_stop_timeout_escalates(void)
{
    char root[256];
    char ready[320];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    uint64_t started;
    uint64_t elapsed;

    if (!nx_tmp_make(root, sizeof(root), "stopto")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(ready, sizeof(ready), "%s/ready", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'trap \"\" TERM; touch %s; exec sleep 30'\n"
                   "TimeoutStopSec=1\n",
                   ready);
    NX_CHECK(load_one(&mgr, root, "stubborn", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "stubborn"), NX_OK);
    if (!wait_file(ready, 1000)) {
        NX_CHECK(false);
        return;
    }
    started = now_ms();
    NX_CHECK_INT(nx_manager_stop(&mgr, "stubborn"), NX_OK);
    elapsed = now_ms() - started;
    NX_CHECK_INT(nx_manager_state(&mgr, "stubborn"), NX_SERVICE_STOPPED);
    NX_CHECK(nx_manager_find(&mgr, "stubborn")->stop_timeout_hit);
    NX_CHECK(elapsed >= 900 && elapsed < 3000);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_leader_exit_keeps_group_supervised(void)
{
    char root[256];
    char child_file[320];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "leaderexit")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(child_file, sizeof(child_file), "%s/child.pid", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'sleep 30 & echo $! > %s; exit 0'\n"
                   "TimeoutStopSec=1\n",
                   child_file);
    NX_CHECK(load_one(&mgr, root, "tree", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "tree"), NX_OK);
    NX_CHECK(wait_file(child_file, 1000));
    for (i = 0; i < 200; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_lifecycle_state(&nx_manager_find(&mgr, "tree")->life) == NX_SERVICE_FAILED) {
            break;
        }
        sleep_ms(10);
    }
    {
        nx_service *svc = nx_manager_find(&mgr, "tree");
        NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_FAILED);
        NX_CHECK(svc->has_proc);
        NX_CHECK(svc->group_kill_sent);
        NX_CHECK(svc->proc.pid > 0);
        {
            long old_pid = (long)svc->proc.pid;
            NX_CHECK(nx_manager_start(&mgr, "tree") != NX_OK);
            NX_CHECK_INT((long)svc->proc.pid, old_pid);
        }
    }
    for (i = 0; i < 300; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_lifecycle_state(&nx_manager_find(&mgr, "tree")->life) == NX_SERVICE_STOPPED) {
            break;
        }
        sleep_ms(10);
    }
    {
        nx_service *svc = nx_manager_find(&mgr, "tree");
        NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_STOPPED);
        NX_CHECK(!svc->has_proc);
    }
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static unsigned kill_failures;

static nx_error fail_next_kill(nx_proc *proc, int sig)
{
    if (kill_failures > 0) {
        kill_failures--;
        return NX_ERR_IO;
    }
    return nx_proc_signal(proc, sig);
}
static void nx_test_async_kill_failure_retries(void)
{
    char root[256];
    char child_file[320];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    unsigned i;

    if (!nx_tmp_make(root, sizeof(root), "killretry")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(child_file, sizeof(child_file), "%s/child.pid", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\n"
                   "ExecStart=/bin/sh -c 'sleep 30 & echo $! > %s; exit 0'\n"
                   "TimeoutStopSec=1\n",
                   child_file);
    NX_CHECK(load_one(&mgr, root, "retry", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "retry"), NX_OK);
    NX_CHECK(wait_file(child_file, 1000));
    kill_failures = 1;
    nx_mgr_set_kill_hook(fail_next_kill);
    for (i = 0; i < 200; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_lifecycle_state(&nx_manager_find(&mgr, "retry")->life) == NX_SERVICE_FAILED) {
            break;
        }
        sleep_ms(10);
    }
    svc = nx_manager_find(&mgr, "retry");
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_FAILED);
    NX_CHECK(svc->has_proc);
    NX_CHECK(!svc->group_kill_sent);
    NX_CHECK(strstr(nx_manager_error_message(&mgr), "SIGKILL failed") != NULL);
    NX_CHECK_INT(nx_manager_start(&mgr, "retry"), NX_ERR_CONFLICT);
    svc = nx_manager_find(&mgr, "retry");
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_FAILED);
    for (i = 0; i < 300; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (nx_lifecycle_state(&nx_manager_find(&mgr, "retry")->life) == NX_SERVICE_STOPPED) {
            break;
        }
        sleep_ms(10);
    }
    svc = nx_manager_find(&mgr, "retry");
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_STOPPED);
    NX_CHECK(!svc->has_proc);
    nx_mgr_set_kill_hook(NULL);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_execution_context_reaches_child(void)
{
    char root[256];
    char cwd[320];
    char result[384];
    char body[1024];
    char cmd[512];
    FILE *fp;
    char text[512];
    nx_manager mgr;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "ctxmgr")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(cwd, sizeof(cwd), "%s/cwd", root);
    (void)snprintf(result, sizeof(result), "%s/result", root);
    NX_CHECK(mkdir(cwd, 0700) == 0);
    (void)snprintf(cmd, sizeof(cmd),
                   "printf '%%s|%%s|%%s|%%s' \"$CTX_ENV\" \"$PATH\" \"$PWD\" \"$(umask)\" > '%s'",
                   result);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=%s\nEnvironment=CTX_SEED=manager\n"
                   "Environment=CTX_ENV=$CTX_SEED\nEnvironment=CTX_CWD=%s\n"
                   "WorkingDirectory=${CTX_CWD}\nUmask=0027\nTimeoutStopSec=2\n", cmd, cwd);
    NX_CHECK(load_one(&mgr, root, "context", body, &diag));
    NX_CHECK_INT(nx_manager_start(&mgr, "context"), NX_OK);
    NX_CHECK(wait_file(result, 2000));
    fp = fopen(result, "r");
    NX_CHECK(fp != NULL);
    if (fp != NULL) {
        size_t n = fread(text, 1, sizeof(text) - 1, fp);
        fclose(fp);
        text[n] = '\0';
        NX_CHECK(strstr(text, "manager|" NX_DEFAULT_PATH "|") == text);
        NX_CHECK(strstr(text, cwd) != NULL);
        NX_CHECK(strstr(text, "|0027") != NULL);
    }
    for (unsigned i = 0; i < 100; i++) {
        (void)nx_manager_poll(&mgr, 10);
        if (nx_manager_state(&mgr, "context") == NX_SERVICE_STOPPED) {
            break;
        }
        sleep_ms(10);
    }
    NX_CHECK_INT(nx_manager_state(&mgr, "context"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
static void nx_test_cycle_and_conflict_via_manager(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "cycle")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body), "[Unit]\nRequires=b\n[Service]\nExecStart=/bin/sleep 30\n");
    NX_CHECK(nx_tmp_write(root, "a.service", body));
    (void)snprintf(body, sizeof(body), "[Unit]\nRequires=a\n[Service]\nExecStart=/bin/sleep 30\n");
    NX_CHECK(nx_tmp_write(root, "b.service", body));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "a"), NX_ERR_CYCLE);
    NX_CHECK(strstr(nx_manager_error_message(&mgr), "cycle") != NULL);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

/* A failed start must reclaim the dependencies it already activated instead of
 * waiting for an unrelated later stop/poll cycle. */
static void nx_test_failed_start_releases_dependencies(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;
    nx_service *app;

    if (!nx_tmp_make(root, sizeof(root), "failrelease")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\nTimeoutStopSec=2\n");
    NX_CHECK(nx_tmp_write(root, "dep.service", body));
    (void)snprintf(body, sizeof(body),
                   "[Unit]\nWants=dep\n[Service]\nType=simple\n"
                   "ExecStart=/bin/sleep 30\nTimeoutStopSec=2\n");
    NX_CHECK(nx_tmp_write(root, "app.service", body));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "dep"), NX_SERVICE_RUNNING);

    /* The failed-start path drops the explicit lease and releases the closure. */
    app = nx_manager_find(&mgr, "app");
    NX_CHECK(app != NULL);
    if (app != NULL) {
        app->explicit_active = false;
        app->release_pending = true;
    }
    nx_mgr_release_after_failed_start(&mgr, "app");
    NX_CHECK_INT(nx_manager_wait_state(&mgr, "dep", NX_SERVICE_STOPPED, 1000), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}
int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_lifecycle);
    NX_RUN(nx_test_clean_exit_becomes_stopped);
    NX_RUN(nx_test_parallel_start_and_ordering);
    NX_RUN(nx_test_dependency_failure_propagates);
    NX_RUN(nx_test_missing_required_dependency);
    NX_RUN(nx_test_automatic_restart);
    NX_RUN(nx_test_start_limit_stops_restarts);
    NX_RUN(nx_test_stop_timeout_escalates);
    NX_RUN(nx_test_leader_exit_keeps_group_supervised);
    NX_RUN(nx_test_async_kill_failure_retries);
    NX_RUN(nx_test_execution_context_reaches_child);
    NX_RUN(nx_test_cycle_and_conflict_via_manager);
    NX_RUN(nx_test_failed_start_releases_dependencies);
    NX_TEST_END();
}
