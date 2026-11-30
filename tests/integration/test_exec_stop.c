#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "nexora/service/process.h"
#include "../../src/service/manager_internal.h"

static int exists(const char *path)
{
    return access(path, F_OK) == 0;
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

static void nx_test_exec_stop_runs(void)
{
    char root[256];
    char marker[320];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "execstop")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/stopped-by-exec", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecStop=/bin/sh -c 'touch %s'\nTimeoutStopSec=2\n",
                   marker);
    NX_CHECK(load_one(&mgr, root, "clean", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "clean"), NX_OK);
    NX_CHECK_INT(nx_manager_stop(&mgr, "clean"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "clean"), NX_SERVICE_STOPPED);
    NX_CHECK(exists(marker));
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_exec_stop_timeout_kills_helper(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    struct timespec start;
    struct timespec end;
    long elapsed_ms;

    if (!nx_tmp_make(root, sizeof(root), "execstopkill")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecStop=/bin/sh -c 'trap \"\" TERM; sleep 5'\n"
                   "TimeoutStopSec=1\n");
    NX_CHECK(load_one(&mgr, root, "clean", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "clean"), NX_OK);
    (void)clock_gettime(CLOCK_MONOTONIC, &start);
    NX_CHECK_INT(nx_manager_stop(&mgr, "clean"), NX_OK);
    (void)clock_gettime(CLOCK_MONOTONIC, &end);
    elapsed_ms = (long)(end.tv_sec - start.tv_sec) * 1000 +
                 (end.tv_nsec - start.tv_nsec) / 1000000;
    NX_CHECK(elapsed_ms < 4000);
    NX_CHECK_INT(nx_manager_state(&mgr, "clean"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_exec_stop_orphan_group_killed(void)
{
    char root[256];
    char marker[320];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    struct timespec start;
    struct timespec end;
    long elapsed_ms;

    if (!nx_tmp_make(root, sizeof(root), "execstopgroup")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/exec-ran", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecStop=/bin/sh -c 'touch %s; sleep 30 &'\nTimeoutStopSec=1\n",
                   marker);
    NX_CHECK(load_one(&mgr, root, "clean", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "clean"), NX_OK);
    (void)clock_gettime(CLOCK_MONOTONIC, &start);
    NX_CHECK_INT(nx_manager_stop(&mgr, "clean"), NX_OK);
    (void)clock_gettime(CLOCK_MONOTONIC, &end);
    elapsed_ms = (long)(end.tv_sec - start.tv_sec) * 1000 +
                 (end.tv_nsec - start.tv_nsec) / 1000000;
    NX_CHECK(elapsed_ms < 4500);
    NX_CHECK(exists(marker));
    NX_CHECK_INT(nx_manager_state(&mgr, "clean"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_exec_stop_poll_is_incremental(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    struct timespec start;
    struct timespec end;
    long elapsed_ms;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "execstoppoll")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecStop=/bin/true\nTimeoutStopSec=5\n");
    NX_CHECK(load_one(&mgr, root, "clean", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "clean"), NX_OK);
    svc = nx_manager_find(&mgr, "clean");
    NX_CHECK(svc != NULL);
    nx_proc_init(&svc->exec_stop);
    NX_CHECK_INT(nx_proc_spawn("/bin/sleep 30", &svc->exec_stop, 5000u), NX_OK);
    svc->exec_stop_active = true;
    svc->exec_stop_ran = true;
    svc->exec_stop_kill_sent = false;
    svc->exec_stop_deadline_ms = nx_mgr_now_ms() + 5000u;
    (void)nx_lifecycle_transition(&svc->life, NX_SERVICE_STOPPING, nx_mgr_now_ms(),
                                  "test async ExecStop");
    (void)clock_gettime(CLOCK_MONOTONIC, &start);
    (void)nx_manager_poll(&mgr, 0);
    (void)clock_gettime(CLOCK_MONOTONIC, &end);
    elapsed_ms = (long)(end.tv_sec - start.tv_sec) * 1000 +
                 (end.tv_nsec - start.tv_nsec) / 1000000;
    NX_CHECK(elapsed_ms < 100);
    (void)clock_gettime(CLOCK_MONOTONIC, &start);
    for (i = 0; i < 10; i++) {
        (void)nx_manager_poll(&mgr, 20);
    }
    (void)clock_gettime(CLOCK_MONOTONIC, &end);
    elapsed_ms = (long)(end.tv_sec - start.tv_sec) * 1000 +
                 (end.tv_nsec - start.tv_nsec) / 1000000;
    NX_CHECK(elapsed_ms >= 150);
    (void)nx_proc_signal(&svc->exec_stop, SIGKILL);
    for (i = 0; i < 200 && svc->exec_stop_active; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        (void)nanosleep(&ts, NULL);
    }
    NX_CHECK(!svc->exec_stop_active);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


static int kill_fail_budget;

static nx_error test_kill_once_fails(nx_proc *proc)
{
    if (kill_fail_budget > 0) {
        kill_fail_budget = 0;
        return NX_ERR_IO;
    }
    return nx_proc_signal(proc, SIGKILL);
}

static void nx_test_exec_stop_kill_failure_retries(void)
{
    char root[256];
    char body[1024];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    size_t i;

    if (!nx_tmp_make(root, sizeof(root), "execstopkill")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecStop=/bin/true\nTimeoutStopSec=5\n");
    NX_CHECK(load_one(&mgr, root, "clean", body, &diag));
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "clean"), NX_OK);
    svc = nx_manager_find(&mgr, "clean");
    NX_CHECK(svc != NULL);
    nx_proc_init(&svc->exec_stop);
    NX_CHECK_INT(nx_proc_spawn("/bin/sleep 30", &svc->exec_stop, 5000u), NX_OK);
    svc->exec_stop_active = true;
    svc->exec_stop_ran = true;
    svc->exec_stop_kill_sent = false;
    svc->exec_stop_deadline_ms = nx_mgr_now_ms();
    (void)nx_lifecycle_transition(&svc->life, NX_SERVICE_STOPPING, nx_mgr_now_ms(),
                                  "test ExecStop kill failure");
    kill_fail_budget = 1;
    nx_mgr_set_exec_stop_kill_hook(test_kill_once_fails);
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK(svc->exec_stop_active);
    NX_CHECK(!svc->exec_stop_kill_sent);
    NX_CHECK_INT(nx_manager_state(&mgr, "clean"), NX_SERVICE_STOPPING);
    {
        char reason[256];
        NX_CHECK(nx_lifecycle_reason(&svc->life, reason, sizeof(reason)));
        NX_CHECK(strstr(reason, "will retry") != NULL);
    }
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK(svc->exec_stop_active);
    NX_CHECK(svc->exec_stop_kill_sent);
    NX_CHECK_INT(nx_manager_state(&mgr, "clean"), NX_SERVICE_STOPPING);
    for (i = 0; i < 200 && svc->exec_stop_active; i++) {
        struct timespec ts = {0, 10 * 1000 * 1000};
        (void)nx_manager_poll(&mgr, 0);
        (void)nanosleep(&ts, NULL);
    }
    NX_CHECK(!svc->exec_stop_active);
    nx_mgr_set_exec_stop_kill_hook(NULL);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


static void nx_test_exec_stop_does_not_starve_peer(void)
{
    char root[256];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;
    nx_service *alpha;
    struct timespec ts = {0, 300 * 1000 * 1000};

    if (!nx_tmp_make(root, sizeof(root), "execstopfair")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "alpha.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "ExecStop=/bin/true\nTimeoutStopSec=5\n"));
    NX_CHECK(nx_tmp_write(root, "beta.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'sleep 0.2; exit 7'\nRestart=no\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "alpha"), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "beta"), NX_OK);
    alpha = nx_manager_find(&mgr, "alpha");
    NX_CHECK(alpha != NULL);
    NX_CHECK_INT(nx_manager_state(&mgr, "beta"), NX_SERVICE_RUNNING);
    nx_proc_init(&alpha->exec_stop);
    NX_CHECK_INT(nx_proc_spawn("/bin/sleep 30", &alpha->exec_stop, 5000u), NX_OK);
    alpha->exec_stop_active = true;
    alpha->exec_stop_ran = true;
    alpha->exec_stop_kill_sent = false;
    alpha->exec_stop_deadline_ms = nx_mgr_now_ms() + 5000u;
    (void)nx_lifecycle_transition(&alpha->life, NX_SERVICE_STOPPING, nx_mgr_now_ms(),
                                  "test async ExecStop");
    (void)nanosleep(&ts, NULL);
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK(alpha->exec_stop_active);
    NX_CHECK_INT(nx_manager_state(&mgr, "alpha"), NX_SERVICE_STOPPING);
    NX_CHECK_INT(nx_manager_state(&mgr, "beta"), NX_SERVICE_FAILED);
    (void)nx_proc_signal(&alpha->exec_stop, SIGKILL);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


static void nx_test_exec_stop_spawn_failure_not_silent(void)
{
    char root[256];
    char body[512];
    char reason[160];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    bool done = false;

    if (!nx_tmp_make(root, sizeof(root), "execstopspawn")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body), "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecStop=/bin/true\nTimeoutStopSec=2\n");
    NX_CHECK(load_one(&mgr, root, "spawnfail", body, &diag));
    NX_CHECK_INT(nx_manager_start(&mgr, "spawnfail"), NX_OK);
    svc = nx_manager_find(&mgr, "spawnfail");
    NX_CHECK(svc != NULL);
    svc->unit.exec_stop[0] = '\0';
    svc->unit.has_exec_stop = true;
    NX_CHECK_INT(nx_mgr_stop_step(&mgr, svc, &done), NX_OK);
    NX_CHECK(svc->exec_stop_ran);
    NX_CHECK(svc->fail_after_stop);
    NX_CHECK(nx_lifecycle_reason(&svc->life, reason, sizeof(reason)));
    NX_CHECK(strstr(reason, "ExecStop spawn failed") != NULL);
    svc->fail_after_stop = false;
    (void)nx_manager_shutdown(&mgr);
}

/* Simulates stop-deadline expiry while the leader and group are still alive.
 * This exercises the convergence branch, not a real kernel D-state task. */
static void nx_test_stop_deadline_exceeded_while_alive_converges_to_failed(void)
{
    char root[256];
    char body[512];
    char reason[160];
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    bool done = false;

    if (!nx_tmp_make(root, sizeof(root), "stuckstop")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(body, sizeof(body), "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "TimeoutStopSec=1\n");
    NX_CHECK(load_one(&mgr, root, "stuck", body, &diag));
    NX_CHECK_INT(nx_manager_start(&mgr, "stuck"), NX_OK);
    svc = nx_manager_find(&mgr, "stuck");
    NX_CHECK(svc != NULL);
    (void)nx_lifecycle_transition(&svc->life, NX_SERVICE_STOPPING, nx_mgr_now_ms(),
                                  "test stuck stop");
    svc->stop_deadline_ms = nx_mgr_now_ms() - 5000u;
    NX_CHECK_INT(nx_mgr_stop_step(&mgr, svc, &done), NX_ERR_IO);
    NX_CHECK(done);
    NX_CHECK_INT(nx_lifecycle_state(&svc->life), NX_SERVICE_FAILED);
    NX_CHECK(svc->has_proc);
    NX_CHECK(nx_lifecycle_reason(&svc->life, reason, sizeof(reason)));
    NX_CHECK(strstr(reason, "unkillable") != NULL);
    (void)nx_manager_shutdown(&mgr);
}

/* A stop that already failed must not be overridden by Restart= when the
 * process finally exits. Cover both policies that would otherwise restart. */
static void nx_test_stop_failure_delayed_exit_does_not_restart(void)
{
    static const char *policies[] = {"always", "on-failure"};
    size_t p;

    for (p = 0; p < sizeof(policies) / sizeof(policies[0]); p++) {
        char root[256];
        char body[512];
        char suffix[32];
        nx_manager mgr;
        nx_unit_diag diag;
        nx_service *svc;
        bool done = false;
        size_t i;

        (void)snprintf(suffix, sizeof(suffix), "norestart%zu", p);
        if (!nx_tmp_make(root, sizeof(root), suffix)) {
            NX_CHECK(false);
            return;
        }
        (void)snprintf(body, sizeof(body),
                       "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                       "Restart=%s\nRestartSec=1\nTimeoutStopSec=1\n", policies[p]);
        NX_CHECK(load_one(&mgr, root, "stuck", body, &diag));
        NX_CHECK_INT(nx_manager_start(&mgr, "stuck"), NX_OK);
        svc = nx_manager_find(&mgr, "stuck");
        NX_CHECK(svc != NULL);
        (void)nx_lifecycle_transition(&svc->life, NX_SERVICE_STOPPING, nx_mgr_now_ms(),
                                      "test stuck stop");
        svc->stop_deadline_ms = nx_mgr_now_ms() - 5000u;
        NX_CHECK_INT(nx_mgr_stop_step(&mgr, svc, &done), NX_ERR_IO);
        NX_CHECK(done);
        NX_CHECK(svc->fail_after_stop);
        NX_CHECK_INT(nx_proc_signal(&svc->proc, SIGKILL), NX_OK);
        for (i = 0; i < 200 && svc->has_proc; i++) {
            struct timespec ts = {0, 5 * 1000 * 1000};
            (void)nx_manager_poll(&mgr, 0);
            (void)nanosleep(&ts, NULL);
        }
        NX_CHECK(!svc->has_proc);
        NX_CHECK_INT(nx_manager_state(&mgr, "stuck"), NX_SERVICE_FAILED);
        NX_CHECK(!svc->restart_pending);
        NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    }
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_exec_stop_runs);
    NX_RUN(nx_test_exec_stop_timeout_kills_helper);
    NX_RUN(nx_test_exec_stop_orphan_group_killed);
    NX_RUN(nx_test_exec_stop_poll_is_incremental);
    NX_RUN(nx_test_exec_stop_kill_failure_retries);
    NX_RUN(nx_test_exec_stop_does_not_starve_peer);
    NX_RUN(nx_test_exec_stop_spawn_failure_not_silent);
    NX_RUN(nx_test_stop_deadline_exceeded_while_alive_converges_to_failed);
    NX_RUN(nx_test_stop_failure_delayed_exit_does_not_restart);
    NX_TEST_END();
}
