#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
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

static pid_t read_child_pid(const char *path)
{
    FILE *f;
    char buf[32];
    long pid = 0;
    unsigned i;

    for (i = 0; i < 3000; i++) {
        f = fopen(path, "r");
        if (f != NULL) {
            bool got = fgets(buf, sizeof(buf), f) != NULL;
            (void)fclose(f);
            if (got) {
                pid = strtol(buf, NULL, 10);
                if (pid > 0) {
                    break;
                }
            }
        }
        sleep_ms(5);
    }
    return (pid_t)pid;
}

static int setup_manager(nx_manager *mgr, char *root, size_t cap, char *child_path,
                         size_t child_cap, nx_unit_diag *diag)
{
    char unit[1024];

    if (!nx_tmp_make(root, cap, "identity")) {
        return 0;
    }
    (void)snprintf(child_path, child_cap, "%s/child.pid", root);
    (void)snprintf(unit, sizeof(unit),
                   "[Service]\n"
                   "ExecStart=/bin/sh -c 'sleep 30 & echo $! > %s; exit 0'\n"
                   "Restart=no\nTimeoutStartSec=2\nTimeoutStopSec=1\n",
                   child_path);
    if (!nx_tmp_write(root, "app.service", unit)) {
        return 0;
    }
    nx_manager_init(mgr);
    return nx_manager_load_dir(mgr, root, diag) == NX_OK;
}

static void check_identity_lost(nx_manager *mgr, nx_service *svc, pid_t child)
{
    const char *err;

    NX_CHECK(svc->has_proc);
    NX_CHECK(svc->proc.reaped);
    NX_CHECK(svc->proc.identity_lost);
    NX_CHECK(nx_proc_group_alive(&svc->proc));
    NX_CHECK_INT(kill(child, 0), 0);
    NX_CHECK(nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_stop(mgr, "app"), NX_ERR_IO);
    NX_CHECK(svc->has_proc);
    NX_CHECK(nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPED);
    err = nx_manager_error_message(mgr);
    NX_CHECK(strstr(err, "identity lost") != NULL);
}

static void drive_auto_reap(int mode)
{
    struct sigaction old;
    struct sigaction act;
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    char root[160];
    char child_path[200];
    pid_t child;
    unsigned i;

    memset(&act, 0, sizeof(act));
    if (mode == 0) {
        act.sa_handler = SIG_IGN;
    } else {
        act.sa_handler = SIG_DFL;
        act.sa_flags = SA_NOCLDWAIT;
    }
    (void)sigemptyset(&act.sa_mask);
    if (sigaction(SIGCHLD, &act, &old) != 0) {
        NX_CHECK(false);
        return;
    }
    if (!setup_manager(&mgr, root, sizeof(root), child_path, sizeof(child_path), &diag)) {
        NX_CHECK(false);
        (void)sigaction(SIGCHLD, &old, NULL);
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    svc = nx_manager_find(&mgr, "app");
    child = read_child_pid(child_path);
    NX_CHECK(child > 0);
    for (i = 0; i < 300; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (svc->has_proc && svc->proc.identity_lost) {
            break;
        }
        sleep_ms(5);
    }
    check_identity_lost(&mgr, svc, child);
    if (child > 0) {
        (void)kill(child, SIGKILL);
    }
    for (i = 0; i < 300 && svc->has_proc; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(5);
    }
    NX_CHECK(!svc->has_proc);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    (void)sigaction(SIGCHLD, &old, NULL);
}

static void nx_test_sigchld_ignored(void)
{
    drive_auto_reap(0);
}

static void nx_test_sigchld_nocldwait(void)
{
    drive_auto_reap(1);
}

static void nx_test_external_reap_keeps_supervision(void)
{
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    char root[160];
    char child_path[200];
    pid_t child;
    int status = 0;
    unsigned i;

    if (!setup_manager(&mgr, root, sizeof(root), child_path, sizeof(child_path), &diag)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    svc = nx_manager_find(&mgr, "app");
    child = read_child_pid(child_path);
    NX_CHECK(child > 0);
    NX_CHECK_INT(waitpid(svc->proc.pid, &status, 0), svc->proc.pid);
    (void)nx_manager_poll(&mgr, 0);
    NX_CHECK(svc->proc.identity_lost);
    check_identity_lost(&mgr, svc, child);
    if (child > 0) {
        (void)kill(child, SIGKILL);
    }
    for (i = 0; i < 300 && svc->has_proc; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(5);
    }
    NX_CHECK(!svc->has_proc);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static int seeded_scan_mode;
static int seeded_scan_calls;

static nx_proc_group_scan seeded_scan(pid_t pgid, pid_t exclude)
{
    (void)pgid;
    (void)exclude;
    seeded_scan_calls++;
    if (seeded_scan_mode == 0) {
        return seeded_scan_calls == 1 ? NX_PROC_SCAN_EMPTY : NX_PROC_SCAN_MEMBER;
    }
    return NX_PROC_SCAN_UNKNOWN;
}

static nx_error reject_kill(nx_proc *proc, int sig)
{
    (void)proc;
    (void)sig;
    return NX_ERR_IO;
}

static void run_scan_guard(int mode)
{
    nx_manager mgr;
    nx_unit_diag diag;
    nx_service *svc;
    char root[160];
    char child_path[200];
    pid_t child;
    unsigned i;

    if (!setup_manager(&mgr, root, sizeof(root), child_path, sizeof(child_path), &diag)) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK_INT(nx_manager_start(&mgr, "app"), NX_OK);
    svc = nx_manager_find(&mgr, "app");
    child = read_child_pid(child_path);
    NX_CHECK(child > 0);
    seeded_scan_mode = mode;
    seeded_scan_calls = 0;
    nx_proc_set_scan_hook(seeded_scan);
    nx_mgr_set_kill_hook(reject_kill);
    for (i = 0; i < 300; i++) {
        (void)nx_manager_poll(&mgr, 0);
        if (svc->proc.exited) {
            break;
        }
        sleep_ms(5);
    }
    NX_CHECK(svc->proc.exited);
    for (i = 0; i < 10; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(5);
    }
    NX_CHECK(svc->group_kill_sent);
    NX_CHECK_INT(svc->proc.group_kill_attempts, 3);
    NX_CHECK(svc->has_proc);
    NX_CHECK(!svc->proc.reaped);
    NX_CHECK(nx_lifecycle_state(&svc->life) != NX_SERVICE_STOPPED);
    NX_CHECK_INT(kill(child, 0), 0);
    nx_proc_set_scan_hook(NULL);
    nx_mgr_set_kill_hook(NULL);
    if (child > 0) {
        (void)kill(child, SIGKILL);
    }
    for (i = 0; i < 300 && svc->has_proc; i++) {
        (void)nx_manager_poll(&mgr, 0);
        sleep_ms(5);
    }
    NX_CHECK(!svc->has_proc);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_scan_race_does_not_reap(void)
{
    run_scan_guard(0);
}

static void nx_test_unknown_scan_keeps_supervision(void)
{
    run_scan_guard(1);
}

int main(void)
{
    NX_TEST_BEGIN();
    nx_proc_set_cgroup_root("");
    NX_RUN(nx_test_sigchld_ignored);
    NX_RUN(nx_test_sigchld_nocldwait);
    NX_RUN(nx_test_external_reap_keeps_supervision);
    NX_RUN(nx_test_scan_race_does_not_reap);
    NX_RUN(nx_test_unknown_scan_keeps_supervision);
    NX_TEST_END();
}
