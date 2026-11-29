#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"
#include "nexora/service/process.h"
#include "../../src/service/process_internal.h"

static char nx_reject_base[300];

static bool nx_reject_first_base(const char *base)
{
    return strcmp(base, nx_reject_base) != 0;
}

static void nx_test_containment_create_skips_unusable_candidate(void)
{
    char root[256];
    char base1[300];
    char base2[300];
    char path[400];
    const char *bases[2];
    struct nx_proc_containment *containment;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "cgcreate"));
    (void)snprintf(base1, sizeof(base1), "%s/a", root);
    (void)snprintf(base2, sizeof(base2), "%s/b", root);
    NX_CHECK_INT(mkdir(base1, 0700), 0);
    NX_CHECK_INT(mkdir(base2, 0700), 0);
    NX_CHECK(nx_tmp_write(base1, "cgroup.controllers", "cpu\n"));
    NX_CHECK(nx_tmp_write(base1, "cgroup.procs", "1\n"));
    NX_CHECK(nx_tmp_write(base2, "cgroup.controllers", "cpu\n"));
    NX_CHECK(nx_tmp_write(base2, "cgroup.procs", "1\n"));
    bases[0] = base1;
    bases[1] = base2;
    (void)snprintf(nx_reject_base, sizeof(nx_reject_base), "%s", base1);
    nx_proc_set_cgroup_mkdir_hook(nx_reject_first_base);

    containment = nx_proc_containment_create_from_bases(bases, 2);
    NX_CHECK(containment != NULL);
    if (containment != NULL) {
        NX_CHECK(strncmp(nx_proc_containment_path(containment), base2,
                         strlen(base2)) == 0);
        NX_CHECK_INT(nx_proc_containment_destroy(containment), NX_OK);
    }
    nx_proc_set_cgroup_mkdir_hook(NULL);

    (void)snprintf(path, sizeof(path), "%s/cgroup.controllers", base1);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/cgroup.procs", base1);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/cgroup.controllers", base2);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/cgroup.procs", base2);
    (void)unlink(path);
    (void)rmdir(base1);
    (void)rmdir(base2);
    (void)rmdir(root);
}

static void nx_test_pending_cleanup_retains_and_retries(void)
{
    char root[256];
    char base[300];
    char path[400];
    const char *bases[1];
    struct nx_proc_containment *containment;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "cgpending"));
    (void)snprintf(base, sizeof(base), "%s/base", root);
    NX_CHECK_INT(mkdir(base, 0700), 0);
    NX_CHECK(nx_tmp_write(base, "cgroup.controllers", "cpu\n"));
    NX_CHECK(nx_tmp_write(base, "cgroup.procs", "1\n"));
    bases[0] = base;
    containment = nx_proc_containment_create_from_bases(bases, 1);
    NX_CHECK(containment != NULL);
    if (containment == NULL) {
        return;
    }
    NX_CHECK(nx_tmp_write(nx_proc_containment_path(containment), "junk", "x"));
    NX_CHECK_INT(nx_proc_containment_destroy(containment), NX_ERR_IO);
    nx_proc_containment_retain(containment, 0);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);
    NX_CHECK_INT(nx_proc_pending_cleanup_step(), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);

    (void)snprintf(path, sizeof(path), "%s/junk", nx_proc_containment_path(containment));
    NX_CHECK_INT(unlink(path), 0);
    NX_CHECK_INT(nx_proc_pending_cleanup_step(), NX_OK);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);

    (void)snprintf(path, sizeof(path), "%s/cgroup.controllers", base);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/cgroup.procs", base);
    (void)unlink(path);
    (void)rmdir(base);
    (void)rmdir(root);
}


static int nx_fake_wait_mode;
static pid_t nx_fake_waitpid(pid_t pid, int *status, int options)
{
    (void)status;
    (void)options;
    if (nx_fake_wait_mode == 0) {
        return 0;
    }
    if (nx_fake_wait_mode == 2) {
        errno = EINVAL;
        return -1;
    }
    if (nx_fake_wait_mode == 3) {
        errno = EINTR;
        return -1;
    }
    return pid;
}

static int nx_fake_kill(pid_t pid, int sig)
{
    (void)pid;
    (void)sig;
    if (nx_fake_wait_mode == 0) {
        errno = EPERM;
        return -1;
    }
    return 0;
}

static int nx_fake_kill_eintr(pid_t pid, int sig)
{
    static int calls;

    (void)pid;
    (void)sig;
    if (calls++ == 0) {
        errno = EINTR;
        return -1;
    }
    return 0;
}

static int nx_fake_kill_eperm(pid_t pid, int sig)
{
    (void)pid;
    (void)sig;
    errno = EPERM;
    return -1;
}

static int nx_fake_kill_esrch(pid_t pid, int sig)
{
    (void)pid;
    (void)sig;
    errno = ESRCH;
    return -1;
}

static void nx_sleep_ms(unsigned ms)
{
    struct timespec ts = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L};

    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static nx_error nx_fake_cgroup_kill_ok(void)
{
    return NX_OK;
}

static pid_t nx_fake_wait_never(pid_t pid, int *status, int options)
{
    (void)pid;
    (void)status;
    (void)options;
    errno = 0;
    return 0;
}

static struct nx_proc_containment *nx_make_test_containment(char *root, size_t root_cap,
                                                            char *base, size_t base_cap)
{
    const char *bases[1];
    struct nx_proc_containment *containment;

    NX_CHECK(nx_tmp_make(root, root_cap, "cghook"));
    (void)snprintf(base, base_cap, "%s/base", root);
    NX_CHECK_INT(mkdir(base, 0700), 0);
    NX_CHECK(nx_tmp_write(base, "cgroup.controllers", "cpu\n"));
    NX_CHECK(nx_tmp_write(base, "cgroup.procs", "1\n"));
    bases[0] = base;
    containment = nx_proc_containment_create_from_bases(bases, 1);
    NX_CHECK(containment != NULL);
    return containment;
}

static void nx_cleanup_test_base(const char *root, const char *base,
                                 const char *const *bases, size_t n)
{
    char path[400];

    if (bases != NULL) {
        for (size_t i = 0; i < n; i++) {
            (void)snprintf(path, sizeof(path), "%s/cgroup.controllers", bases[i]);
            (void)unlink(path);
            (void)snprintf(path, sizeof(path), "%s/cgroup.procs", bases[i]);
            (void)unlink(path);
            (void)rmdir(bases[i]);
        }
    }
    (void)snprintf(path, sizeof(path), "%s/cgroup.controllers", base);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/cgroup.procs", base);
    (void)unlink(path);
    (void)rmdir(base);
    (void)rmdir(root);
}

static void nx_test_pending_cleanup_hooks_and_manager(void)
{
    char root[256];
    char base[300];
    char path[400];
    struct nx_proc_containment *containment;
    nx_manager mgr;

    nx_manager_init(&mgr);
    containment = nx_make_test_containment(root, sizeof(root), base, sizeof(base));
    if (containment == NULL) {
        return;
    }
    nx_proc_containment_retain(containment, 9999);
    nx_fake_wait_mode = 0;
    nx_proc_set_pending_cleanup_hooks(nx_fake_waitpid, nx_fake_kill);
    (void)nx_manager_poll(&mgr, 1);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);
    (void)snprintf(mgr.last_error, sizeof(mgr.last_error), "service failure sentinel");
    NX_CHECK_STR(nx_manager_error_message(&mgr), "service failure sentinel");
    NX_CHECK(strstr(nx_manager_cleanup_error_message(&mgr),
                    "pending containment cleanup") != NULL);

    nx_fake_wait_mode = 2;
    NX_CHECK_INT(nx_proc_pending_cleanup_step(), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);
    nx_fake_wait_mode = 3;
    NX_CHECK_INT(nx_proc_pending_cleanup_step(), NX_OK);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);

    nx_fake_wait_mode = 0;
    nx_proc_set_pending_cleanup_hooks(nx_fake_waitpid, nx_fake_kill_eintr);
    NX_CHECK_INT(nx_proc_pending_cleanup_step(), NX_OK);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);

    nx_fake_wait_mode = 1;
    nx_proc_set_pending_cleanup_hooks(nx_fake_waitpid, nx_fake_kill);
    (void)nx_manager_poll(&mgr, 1);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    NX_CHECK_STR(nx_manager_error_message(&mgr), "service failure sentinel");
    NX_CHECK_STR(nx_manager_cleanup_error_message(&mgr), "");
    nx_proc_set_pending_cleanup_hooks(NULL, NULL);

    (void)snprintf(path, sizeof(path), "%s/cgroup.controllers", base);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/cgroup.procs", base);
    (void)unlink(path);
    (void)rmdir(base);
    (void)rmdir(root);
}

static pid_t nx_start_group_child(void)
{
    int ready[2] = {-1, -1};
    pid_t pid;
    char ch;

    if (pipe(ready) != 0) {
        NX_CHECK(false);
        return -1;
    }
    pid = fork();
    NX_CHECK(pid >= 0);
    if (pid == 0) {
        close(ready[0]);
        (void)setpgid(0, 0);
        ch = 'r';
        {
            ssize_t wr = write(ready[1], &ch, 1);
            (void)wr;
        }
        close(ready[1]);
        for (;;) {
            pause();
        }
    }
    close(ready[1]);
    if (read(ready[0], &ch, 1) != 1) {
        NX_CHECK(false);
    }
    close(ready[0]);
    return pid;
}

static void nx_test_abort_spawn_kills_reaps_and_releases(void)
{
    char root[256];
    char base[300];
    char path[400];
    struct nx_proc_containment *containment;
    pid_t pid;
    int status;

    containment = nx_make_test_containment(root, sizeof(root), base, sizeof(base));
    if (containment == NULL) {
        return;
    }
    (void)snprintf(path, sizeof(path), "%s", nx_proc_containment_path(containment));
    pid = nx_start_group_child();
    nx_proc_abort_spawn_child(pid, containment);
    NX_CHECK_INT(waitpid(pid, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
    NX_CHECK(access(path, F_OK) != 0);
    nx_cleanup_test_base(root, base, NULL, 0);
}

static void nx_test_abort_spawn_retains_failed_destroy(void)
{
    char root[256];
    char base[300];
    char path[400];
    struct nx_proc_containment *containment;
    pid_t pid;

    containment = nx_make_test_containment(root, sizeof(root), base, sizeof(base));
    if (containment == NULL) {
        return;
    }
    NX_CHECK(nx_tmp_write(nx_proc_containment_path(containment), "junk", "x"));
    pid = nx_start_group_child();
    nx_proc_abort_spawn_child(pid, containment);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);
    (void)snprintf(path, sizeof(path), "%s/junk", nx_proc_containment_path(containment));
    NX_CHECK_INT(unlink(path), 0);
    NX_CHECK_INT(nx_proc_pending_cleanup_step(), NX_OK);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    nx_cleanup_test_base(root, base, NULL, 0);
}

static void nx_test_abort_spawn_survives_containment_kill_failure(void)
{
    char root[256];
    char base[300];
    struct nx_proc_containment *containment;
    pid_t pid;
    int status;

    containment = nx_make_test_containment(root, sizeof(root), base, sizeof(base));
    if (containment == NULL) {
        return;
    }
    /* No cgroup.kill file: the containment kill fails, but the verified
     * process group is still a valid termination route. */
    pid = nx_start_group_child();
    NX_CHECK_INT(nx_proc_abort_spawn_child(pid, containment), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    NX_CHECK_INT(waitpid(pid, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
    nx_cleanup_test_base(root, base, NULL, 0);
}

static void nx_test_abort_spawn_group_esrch_falls_back_to_child(void)
{
    char root[256];
    char base[300];
    struct nx_proc_containment *containment;
    pid_t pid;
    int status;

    containment = nx_make_test_containment(root, sizeof(root), base, sizeof(base));
    if (containment == NULL) {
        return;
    }
    nx_proc_set_containment_kill_hook(nx_fake_cgroup_kill_ok);
    nx_proc_set_spawn_abort_kill_hooks(nx_fake_kill_esrch, NULL);
    pid = nx_start_group_child();
    NX_CHECK_INT(nx_proc_abort_spawn_child(pid, containment), NX_OK);
    nx_proc_set_spawn_abort_kill_hooks(NULL, NULL);
    nx_proc_set_containment_kill_hook(NULL);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    NX_CHECK_INT(waitpid(pid, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
    nx_cleanup_test_base(root, base, NULL, 0);
}

static void nx_test_abort_spawn_group_eperm_falls_back_to_child(void)
{
    pid_t pid;
    int status;

    nx_proc_set_spawn_abort_kill_hooks(nx_fake_kill_eperm, NULL);
    pid = nx_start_group_child();
    NX_CHECK_INT(nx_proc_abort_spawn_child(pid, NULL), NX_OK);
    nx_proc_set_spawn_abort_kill_hooks(NULL, NULL);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    NX_CHECK_INT(waitpid(pid, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
}

static void nx_test_abort_spawn_unconfirmed_kill_is_retried(void)
{
    char root[256];
    char base[300];
    struct nx_proc_containment *containment;
    pid_t pid;
    int status;

    containment = nx_make_test_containment(root, sizeof(root), base, sizeof(base));
    if (containment == NULL) {
        return;
    }
    nx_proc_set_containment_kill_hook(nx_fake_cgroup_kill_ok);
    nx_proc_set_spawn_abort_kill_hooks(nx_fake_kill_eperm, nx_fake_kill_eperm);
    pid = nx_start_group_child();
    NX_CHECK_INT(nx_proc_abort_spawn_child(pid, containment), NX_ERR_IO);
    nx_proc_set_spawn_abort_kill_hooks(NULL, NULL);
    nx_proc_set_containment_kill_hook(NULL);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);

    nx_proc_set_pending_cleanup_hooks(NULL, NULL);
    for (int i = 0; i < 20 && nx_proc_pending_cleanup_count() > 0; i++) {
        (void)nx_proc_pending_cleanup_step();
        nx_sleep_ms(2u);
    }
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    NX_CHECK_INT(waitpid(pid, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
    nx_cleanup_test_base(root, base, NULL, 0);
}

static void nx_test_abort_spawn_reap_window_exhausted_retains(void)
{
    pid_t pid;
    int status;

    pid = nx_start_group_child();
    nx_proc_set_spawn_abort_wait_hook(nx_fake_wait_never);
    NX_CHECK_INT(nx_proc_abort_spawn_child(pid, NULL), NX_ERR_IO);
    nx_proc_set_spawn_abort_wait_hook(NULL);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);
    for (int i = 0; i < 20 && nx_proc_pending_cleanup_count() > 0; i++) {
        (void)nx_proc_pending_cleanup_step();
        nx_sleep_ms(2u);
    }
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    NX_CHECK_INT(waitpid(pid, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
}

static void nx_test_abort_spawn_timeout_path(void)
{
    nx_proc proc;
    int status;

    /* Disable automatic containment so this exercises the exact
     * spawn_internal timeout -> abort path without host cgroup state. */
    nx_proc_set_cgroup_root("");
    nx_proc_set_spawn_child_delay_ms(100);
    NX_CHECK_INT(nx_proc_spawn("exit 0", &proc, 1), NX_ERR_TIMEOUT);
    NX_CHECK_INT(proc.pid, -1);
    nx_proc_set_spawn_child_delay_ms(0);
    nx_proc_set_cgroup_root(NULL);
    NX_CHECK_INT(waitpid(-1, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
}

static void nx_test_pending_orphan_child_reaped(void)
{
    pid_t pid;
    int status;

    pid = nx_start_group_child();
    NX_CHECK_INT(nx_proc_pending_child_retain(pid), NX_OK);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);
    for (int i = 0; i < 20 && nx_proc_pending_cleanup_count() > 0; i++) {
        (void)nx_proc_pending_cleanup_step();
        nx_sleep_ms(2u);
    }
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    NX_CHECK_INT(waitpid(pid, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_containment_create_skips_unusable_candidate);
    NX_RUN(nx_test_pending_cleanup_retains_and_retries);
    NX_RUN(nx_test_pending_cleanup_hooks_and_manager);
    NX_RUN(nx_test_abort_spawn_kills_reaps_and_releases);
    NX_RUN(nx_test_abort_spawn_retains_failed_destroy);
    NX_RUN(nx_test_abort_spawn_survives_containment_kill_failure);
    NX_RUN(nx_test_abort_spawn_group_esrch_falls_back_to_child);
    NX_RUN(nx_test_abort_spawn_group_eperm_falls_back_to_child);
    NX_RUN(nx_test_abort_spawn_unconfirmed_kill_is_retried);
    NX_RUN(nx_test_abort_spawn_reap_window_exhausted_retains);
    NX_RUN(nx_test_abort_spawn_timeout_path);
    NX_RUN(nx_test_pending_orphan_child_reaped);
    NX_TEST_END();
}
