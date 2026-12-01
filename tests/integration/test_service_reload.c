#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <dirent.h>
#include <sys/stat.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "manager_internal.h"

#ifndef NX_MANAGER_CLI
#define NX_MANAGER_CLI "build/tools/nx-manager"
#endif

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    int count = 0;

    if (d == NULL) {
        return -1;
    }
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] != '.') {
            count++;
        }
    }
    (void)closedir(d);
    return count;
}

static uint64_t mono_ms(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static bool wait_phase(nx_manager *mgr, const char *name, nx_service_phase want, int ms)
{
    int waited = 0;
    while (waited < ms) {
        (void)nx_manager_poll(mgr, 20);
        if (nx_manager_phase(mgr, name) == want) {
            return true;
        }
        waited += 20;
    }
    return nx_manager_phase(mgr, name) == want;
}

static void nx_test_cli_reload_has_no_false_control_path(void)
{
    char root[256];
    char cmd[8192];
    char exe[PATH_MAX];
    char *slash;
    ssize_t n;
    int status;

    if (!nx_tmp_make(root, sizeof(root), "reloadcli")) {
        NX_CHECK(false);
        return;
    }
    n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    NX_CHECK(n > 0);
    if (n <= 0) {
        return;
    }
    exe[n] = '\0';
    slash = strrchr(exe, '/');
    NX_CHECK(slash != NULL);
    if (slash == NULL) {
        return;
    }
    *slash = '\0';
    slash = strrchr(exe, '/');
    NX_CHECK(slash != NULL);
    if (slash == NULL) {
        return;
    }
    *slash = '\0';
    NX_CHECK(nx_tmp_write(root, "cli.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "ExecReload=/bin/true\nTimeoutStopSec=2\n"));
    (void)snprintf(cmd, sizeof(cmd), "%s %s reload cli >/dev/null 2>&1",
                   NX_MANAGER_CLI, root);
    status = system(cmd);
    /* Exit 2 documents "unsupported", not a fake successful reload. */
    NX_CHECK(WIFEXITED(status));
    NX_CHECK_INT(WEXITSTATUS(status), 2);
}

static void nx_test_reload_is_outside_the_state_machine(void)
{
    char root[256];
    char unit[1024];
    char marker[300];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;
    nx_service *svc;
    pid_t main_pid;

    if (!nx_tmp_make(root, sizeof(root), "reload")) {
        NX_CHECK(false);
        return;
    }
    if (snprintf(marker, sizeof(marker), "%s/reload.marker", root) < 0) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(unit, sizeof(unit),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecReload=/bin/sh -c 'touch %s; sleep 0.2'\nTimeoutStopSec=2\n",
                   marker);
    NX_CHECK(nx_tmp_write(root, "reload.service", unit));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "reload"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "reload"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_phase(&mgr, "reload"), NX_PHASE_ACTIVE);
    svc = nx_manager_find(&mgr, "reload");
    NX_CHECK(svc != NULL);
    main_pid = svc->proc.pid;
    NX_CHECK(main_pid > 0);
    (void)unlink(marker);

    NX_CHECK_INT(nx_manager_reload(&mgr, "reload"), NX_OK);
    /* reloading is a phase, never an added nx_service_state. */
    NX_CHECK_INT(nx_manager_state(&mgr, "reload"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_phase(&mgr, "reload"), NX_PHASE_RELOADING);
    NX_CHECK_INT(nx_manager_reload(&mgr, "reload"), NX_ERR_CONFLICT);
    NX_CHECK(wait_phase(&mgr, "reload", NX_PHASE_ACTIVE, 2000));
    NX_CHECK_INT(nx_manager_state(&mgr, "reload"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(access(marker, F_OK), 0);
    svc = nx_manager_find(&mgr, "reload");
    NX_CHECK(svc != NULL);
    NX_CHECK_INT((int)svc->proc.pid, (int)main_pid);
    NX_CHECK(!svc->reload_active);

    NX_CHECK_INT(nx_manager_reload(&mgr, "missing"), NX_ERR_NOT_FOUND);
    /* Stopping while reload is active aborts the helper before settlement. */
    NX_CHECK_INT(nx_manager_reload(&mgr, "reload"), NX_OK);
    NX_CHECK_INT(nx_manager_phase(&mgr, "reload"), NX_PHASE_RELOADING);
    NX_CHECK_INT(nx_manager_stop(&mgr, "reload"), NX_OK);
    NX_CHECK_INT(nx_manager_phase(&mgr, "reload"), NX_PHASE_INACTIVE);
    NX_CHECK(!nx_manager_find(&mgr, "reload")->reload_active);
    NX_CHECK_INT(nx_manager_reload(&mgr, "reload"), NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_parallel_reload_cycles(void)
{
    static const char *names[] = {"alpha", "beta", "gamma"};
    char root[256];
    char unit[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;
    pid_t pids[3];
    int before;
    int after;

    if (!nx_tmp_make(root, sizeof(root), "reloadcycles")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(unit, sizeof(unit),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecReload=/bin/sleep 0.2\nTimeoutStopSec=2\n");
    for (int i = 0; i < 3; i++) {
        char file[64];
        (void)snprintf(file, sizeof(file), "%s.service", names[i]);
        NX_CHECK(nx_tmp_write(root, file, unit));
    }
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    before = count_fds();
    NX_CHECK(before > 0);
    for (int i = 0; i < 3; i++) {
        NX_CHECK_INT(nx_manager_start(&mgr, names[i]), NX_OK);
        pids[i] = nx_manager_find(&mgr, names[i])->proc.pid;
    }
    for (int cycle = 0; cycle < 3; cycle++) {
        for (int i = 0; i < 3; i++) {
            NX_CHECK_INT(nx_manager_reload(&mgr, names[i]), NX_OK);
            NX_CHECK_INT(nx_manager_phase(&mgr, names[i]), NX_PHASE_RELOADING);
        }
        for (int spin = 0; spin < 100; spin++) {
            bool busy = false;
            (void)nx_manager_poll(&mgr, 20);
            for (int i = 0; i < 3; i++) {
                busy |= nx_manager_phase(&mgr, names[i]) == NX_PHASE_RELOADING;
            }
            if (!busy) {
                break;
            }
        }
        for (int i = 0; i < 3; i++) {
            nx_service *svc = nx_manager_find(&mgr, names[i]);
            NX_CHECK_INT(nx_manager_state(&mgr, names[i]), NX_SERVICE_RUNNING);
            NX_CHECK_INT(nx_manager_phase(&mgr, names[i]), NX_PHASE_ACTIVE);
            NX_CHECK(svc != NULL);
            NX_CHECK_INT((int)svc->proc.pid, (int)pids[i]);
        }
    }
    for (int i = 0; i < 3; i++) {
        NX_CHECK_INT(nx_manager_stop(&mgr, names[i]), NX_OK);
        NX_CHECK_INT(nx_manager_phase(&mgr, names[i]), NX_PHASE_INACTIVE);
    }
    after = count_fds();
    NX_CHECK(after > 0);
    NX_CHECK(after <= before + 2);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_reload_does_not_starve_peer(void)
{
    char root[256];
    char unit[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "reloadfair")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(unit, sizeof(unit),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecReload=/bin/sleep 1\nTimeoutStopSec=2\n");
    NX_CHECK(nx_tmp_write(root, "alpha.service", unit));
    NX_CHECK(nx_tmp_write(root, "beta.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'sleep 0.05; exit 7'\nRestart=no\n"
                          "TimeoutStopSec=2\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "alpha"), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "beta"), NX_OK);
    NX_CHECK_INT(nx_manager_reload(&mgr, "alpha"), NX_OK);
    for (int i = 0; i < 15 && nx_manager_state(&mgr, "beta") == NX_SERVICE_RUNNING; i++) {
        (void)nx_manager_poll(&mgr, 20);
    }
    /* alpha's reload helper must not block beta's exit handling. */
    NX_CHECK_INT(nx_manager_state(&mgr, "beta"), NX_SERVICE_FAILED);
    NX_CHECK_INT(nx_manager_phase(&mgr, "alpha"), NX_PHASE_RELOADING);
    NX_CHECK(wait_phase(&mgr, "alpha", NX_PHASE_ACTIVE, 2000));
    NX_CHECK_INT(nx_manager_stop(&mgr, "alpha"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_reload_failure_keeps_service_running(void)
{
    char root[256];
    char unit[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "reloadfail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(unit, sizeof(unit),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecReload=/bin/sh -c 'exit 7'\nTimeoutStopSec=2\n");
    NX_CHECK(nx_tmp_write(root, "fail.service", unit));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "fail"), NX_OK);
    NX_CHECK_INT(nx_manager_reload(&mgr, "fail"), NX_OK);
    NX_CHECK(wait_phase(&mgr, "fail", NX_PHASE_ACTIVE, 2000));
    /* A failed helper is reported, but never closes the main lifecycle. */
    NX_CHECK_INT(nx_manager_state(&mgr, "fail"), NX_SERVICE_RUNNING);
    NX_CHECK(nx_manager_find(&mgr, "fail")->has_proc);
    NX_CHECK_INT(nx_manager_stop(&mgr, "fail"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_reload_timeout_is_bounded(void)
{
    char root[256];
    char unit[1024];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;
    uint64_t start;
    uint64_t elapsed;

    if (!nx_tmp_make(root, sizeof(root), "reloadtimeout")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(unit, sizeof(unit),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "ExecReload=/bin/sleep 5\nTimeoutStopSec=1\n");
    NX_CHECK(nx_tmp_write(root, "slow.service", unit));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "slow"), NX_OK);
    start = mono_ms();
    NX_CHECK_INT(nx_manager_reload(&mgr, "slow"), NX_OK);
    NX_CHECK(wait_phase(&mgr, "slow", NX_PHASE_ACTIVE, 4000));
    elapsed = mono_ms() - start;
    NX_CHECK(elapsed < 4000u);
    NX_CHECK_INT(nx_manager_state(&mgr, "slow"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_stop(&mgr, "slow"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_reload_requires_exec_reload(void)
{
    char root[256];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "reloadnone")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "plain.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=2\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "plain"), NX_OK);
    NX_CHECK_INT(nx_manager_reload(&mgr, "plain"), NX_ERR_UNSUPPORTED);
    NX_CHECK_INT(nx_manager_state(&mgr, "plain"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_stop(&mgr, "plain"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_phase_projection_covers_all_states(void)
{
    nx_service svc;
    uint64_t now = 0;

    memset(&svc, 0, sizeof(svc));
    nx_lifecycle_init(&svc.life, NX_SERVICE_STOPPED, now, "inactive");
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_INACTIVE);
    svc.restart_pending = true;
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_ACTIVATING);
    svc.restart_pending = false;
    NX_CHECK(nx_lifecycle_transition(&svc.life, NX_SERVICE_STARTING, now, "starting"));
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_ACTIVATING);
    NX_CHECK(nx_lifecycle_transition(&svc.life, NX_SERVICE_RUNNING, now, "running"));
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_ACTIVE);
    svc.reload_active = true;
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_RELOADING);
    NX_CHECK(nx_lifecycle_transition(&svc.life, NX_SERVICE_STOPPING, now, "stopping"));
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_DEACTIVATING);
    NX_CHECK(nx_lifecycle_transition(&svc.life, NX_SERVICE_FAILED, now, "failed"));
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_FAILED);
    svc.reload_active = false;
    svc.restart_pending = true;
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_ACTIVATING);

    /* Operation phase never masks a terminal main-service state. */
    memset(&svc, 0, sizeof(svc));
    nx_lifecycle_init(&svc.life, NX_SERVICE_STOPPED, now, "inactive");
    svc.reload_active = true;
    NX_CHECK_INT(nx_service_phase_of(&svc), NX_PHASE_INACTIVE);
}

static bool fail_reload_reap(void)
{
    return false;
}

static void nx_test_reload_reap_failure_retains_stop(void)
{
    char root[256];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "reloadreap")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "retain.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "ExecReload=/bin/sleep 1\nTimeoutStopSec=2\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "retain"), NX_OK);
    NX_CHECK_INT(nx_manager_reload(&mgr, "retain"), NX_OK);
    nx_mgr_set_reload_reap_hook(fail_reload_reap);
    NX_CHECK_INT(nx_manager_stop(&mgr, "retain"), NX_ERR_IO);
    NX_CHECK_INT(nx_manager_state(&mgr, "retain"), NX_SERVICE_STOPPING);
    NX_CHECK(nx_manager_find(&mgr, "retain")->reload_active);
    /* Remove the injected reap failure; a later stop completes cleanup. */
    nx_mgr_set_reload_reap_hook(NULL);
    NX_CHECK_INT(nx_manager_stop(&mgr, "retain"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "retain"), NX_SERVICE_STOPPED);
    NX_CHECK(!nx_manager_find(&mgr, "retain")->reload_active);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_main_failure_overrides_reloading(void)
{
    char root[256];
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "reloadcrash")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(root, "crash.service",
                          "[Service]\nType=simple\n"
                          "ExecStart=/bin/sh -c 'sleep 0.3; exit 7'\n"
                          "ExecReload=/bin/sleep 1\nRestart=no\nTimeoutStopSec=2\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "crash"), NX_OK);
    NX_CHECK_INT(nx_manager_reload(&mgr, "crash"), NX_OK);
    for (int i = 0; i < 30 && nx_manager_state(&mgr, "crash") == NX_SERVICE_RUNNING; i++) {
        (void)nx_manager_poll(&mgr, 20);
    }
    NX_CHECK_INT(nx_manager_state(&mgr, "crash"), NX_SERVICE_FAILED);
    NX_CHECK_INT(nx_manager_phase(&mgr, "crash"), NX_PHASE_FAILED);
    NX_CHECK(nx_manager_find(&mgr, "crash")->reload_active);
    for (int i = 0; i < 100 && nx_manager_find(&mgr, "crash")->reload_active; i++) {
        (void)nx_manager_poll(&mgr, 20);
    }
    NX_CHECK(!nx_manager_find(&mgr, "crash")->reload_active);
    NX_CHECK_INT(nx_manager_state(&mgr, "crash"), NX_SERVICE_FAILED);
    NX_CHECK_INT(nx_manager_stop(&mgr, "crash"), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}


static void nx_test_control_commands_inherit_exec_context(void)
{
    char root[256];
    char cwd[320];
    char path[384];
    char unit[1024];
    char text[256];
    FILE *fp;
    nx_manager mgr;
    nx_manager_init(&mgr);
    nx_unit_diag diag;

    if (!nx_tmp_make(root, sizeof(root), "reloadctx")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(cwd, sizeof(cwd), "%s/cwd", root);
    NX_CHECK(mkdir(cwd, 0755) == 0);
    (void)snprintf(unit, sizeof(unit),
                   "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                   "Environment=CTL=ctx\nWorkingDirectory=%s\nUmask=0027\n"
                   "ExecReload=/bin/sh -c 'printf \"%%s|%%s|%%s\" \"$CTL\" \"$PWD\" "
                   "\"$(umask)\" > reload.txt'\n"
                   "ExecStop=/bin/sh -c 'printf \"%%s|%%s|%%s\" \"$CTL\" \"$PWD\" "
                   "\"$(umask)\" > stop.txt'\n"
                   "TimeoutStartSec=2\nTimeoutStopSec=2\n",
                   cwd);
    NX_CHECK(nx_tmp_write(root, "ctl.service", unit));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    NX_CHECK_INT(nx_manager_start(&mgr, "ctl"), NX_OK);
    NX_CHECK_INT(nx_manager_reload(&mgr, "ctl"), NX_OK);
    NX_CHECK(wait_phase(&mgr, "ctl", NX_PHASE_ACTIVE, 2000));
    (void)snprintf(path, sizeof(path), "%s/reload.txt", cwd);
    fp = fopen(path, "r");
    if (fp != NULL) {
        size_t n = fread(text, 1, sizeof(text) - 1, fp);
        text[n] = '\0';
        (void)fclose(fp);
    } else {
        text[0] = '\0';
    }
    NX_CHECK(strncmp(text, "ctx|", 4) == 0);
    NX_CHECK(strstr(text, cwd) != NULL);
    NX_CHECK(strstr(text, "|0027") != NULL);
    NX_CHECK_INT(nx_manager_stop(&mgr, "ctl"), NX_OK);
    (void)snprintf(path, sizeof(path), "%s/stop.txt", cwd);
    fp = fopen(path, "r");
    if (fp != NULL) {
        size_t n = fread(text, 1, sizeof(text) - 1, fp);
        text[n] = '\0';
        (void)fclose(fp);
    } else {
        text[0] = '\0';
    }
    NX_CHECK(strncmp(text, "ctx|", 4) == 0);
    NX_CHECK(strstr(text, cwd) != NULL);
    NX_CHECK(strstr(text, "|0027") != NULL);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_phase_projection_covers_all_states);
    NX_RUN(nx_test_cli_reload_has_no_false_control_path);
    NX_RUN(nx_test_reload_is_outside_the_state_machine);
    NX_RUN(nx_test_reload_reap_failure_retains_stop);
    NX_RUN(nx_test_main_failure_overrides_reloading);
    NX_RUN(nx_test_parallel_reload_cycles);
    NX_RUN(nx_test_reload_does_not_starve_peer);
    NX_RUN(nx_test_reload_failure_keeps_service_running);
    NX_RUN(nx_test_reload_timeout_is_bounded);
    NX_RUN(nx_test_reload_requires_exec_reload);
    NX_RUN(nx_test_control_commands_inherit_exec_context);
    NX_TEST_END();
}
