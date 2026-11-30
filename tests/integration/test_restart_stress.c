#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "nexora/service/manager.h"

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    int count = 0;
    struct dirent *e;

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

static void nx_test_repeated_restart_no_fd_leak(void)
{
    char root[256];
    nx_manager mgr;
    nx_unit_diag diag;
    int before;
    int after;
    int i;
    pid_t last_pid;

    if (!nx_tmp_make(root, sizeof(root), "restartstress")) {
        NX_CHECK(false);
        return;
    }
    nx_manager_init(&mgr);
    NX_CHECK(nx_tmp_write(root, "stress.service",
                          "[Service]\nType=simple\nExecStart=/bin/sleep 30\n"
                          "TimeoutStopSec=2\n"));
    NX_CHECK_INT(nx_manager_load_dir(&mgr, root, &diag), NX_OK);
    if (nx_manager_count(&mgr) == 0) {
        return;
    }
    before = count_fds();
    NX_CHECK(before > 0);
    NX_CHECK_INT(nx_manager_start(&mgr, "stress"), NX_OK);
    NX_CHECK_INT(nx_manager_state(&mgr, "stress"), NX_SERVICE_RUNNING);
    last_pid = nx_manager_find(&mgr, "stress")->proc.pid;
    NX_CHECK(last_pid > 0);
    /* Running -> restart -> old exits -> new starts -> RUNNING, repeated. */
    for (i = 0; i < 5; i++) {
        nx_service *svc;
        NX_CHECK_INT(nx_manager_restart(&mgr, "stress"), NX_OK);
        NX_CHECK_INT(nx_manager_state(&mgr, "stress"), NX_SERVICE_RUNNING);
        svc = nx_manager_find(&mgr, "stress");
        NX_CHECK(svc != NULL);
        NX_CHECK(svc->has_proc);
        NX_CHECK(svc->proc.pid > 0);
        NX_CHECK(svc->proc.pid != last_pid);
        NX_CHECK(kill(last_pid, 0) != 0);
        NX_CHECK_INT(errno, ESRCH);
        last_pid = svc->proc.pid;
    }
    for (i = 0; i < 5; i++) {
        nx_service *svc;
        NX_CHECK_INT(nx_manager_stop(&mgr, "stress"), NX_OK);
        NX_CHECK_INT(nx_manager_state(&mgr, "stress"), NX_SERVICE_STOPPED);
        NX_CHECK(!nx_manager_find(&mgr, "stress")->has_proc);
        NX_CHECK_INT(nx_manager_start(&mgr, "stress"), NX_OK);
        NX_CHECK_INT(nx_manager_state(&mgr, "stress"), NX_SERVICE_RUNNING);
        svc = nx_manager_find(&mgr, "stress");
        NX_CHECK(svc != NULL);
        NX_CHECK(svc->has_proc);
        NX_CHECK(svc->proc.pid > 0);
    }
    NX_CHECK_INT(nx_manager_stop(&mgr, "stress"), NX_OK);
    after = count_fds();
    NX_CHECK(after > 0);
    NX_CHECK(after <= before + 1);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_repeated_restart_no_fd_leak);
    NX_TEST_END();
}
