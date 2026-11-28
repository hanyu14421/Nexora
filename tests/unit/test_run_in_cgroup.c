#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/process.h"
#include "../../src/service/process_internal.h"

static bool nx_make_dir(const char *root, const char *rel)
{
    char path[512];

    (void)snprintf(path, sizeof(path), "%s/%s", root, rel);
    return mkdir(path, 0700) == 0;
}

static bool nx_write_text(const char *root, const char *rel, const char *text)
{
    char path[512];
    FILE *f;
    size_t len = strlen(text);
    bool ok;

    (void)snprintf(path, sizeof(path), "%s/%s", root, rel);
    f = fopen(path, "w");
    if (f == NULL) {
        return false;
    }
    ok = fwrite(text, 1, len, f) == len;
    if (fclose(f) != 0) {
        ok = false;
    }
    return ok;
}

static bool nx_make_proc_fixture(const char *root, const char *self,
                                 const char *mountinfo)
{
    return nx_make_dir(root, "proc") && nx_make_dir(root, "proc/self") &&
           nx_write_text(root, "proc/self/cgroup", self) &&
           nx_write_text(root, "proc/self/mountinfo", mountinfo);
}

static bool nx_make_v2_fixture(const char *root, const char *self,
                               const char *mountpoint, const char *mount_root)
{
    char mountinfo[1024];

    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "36 25 0:26 %s %s rw - cgroup2 cgroup rw\n",
                   mount_root, mountpoint);
    return nx_make_proc_fixture(root, self, mountinfo);
}

static void nx_terminate(nx_proc *proc)
{
    struct timespec ts = {0, 1000000L};
    int i;

    NX_CHECK_INT(nx_proc_signal(proc, SIGKILL), NX_OK);
    for (i = 0; i < 200 && !nx_proc_poll(proc); i++) {
        (void)nanosleep(&ts, NULL);
    }
    NX_CHECK(proc->exited);
    nx_proc_reap(proc);
}

static void nx_sleep_ms(unsigned ms)
{
    struct timespec ts = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L};

    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static long nx_read_pid_file(const char *root, const char *rel)
{
    char path[512];
    char text[64];
    FILE *f;
    long pid = -1;

    (void)snprintf(path, sizeof(path), "%s/%s", root, rel);
    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        if (fgets(text, sizeof(text), f) != NULL) {
            pid = strtol(text, NULL, 10);
        }
        (void)fclose(f);
    }
    return pid;
}

static void nx_test_absolute_existing_cgroup(void)
{
    char root[256];
    char path[512];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcg"));
    NX_CHECK(nx_make_dir(root, "v1"));
    NX_CHECK(nx_tmp_write(root, "v1/cgroup.procs", ""));
    NX_CHECK(nx_make_v2_fixture(root, "0::/manager\n", root, "/"));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/v1"), NX_OK);

    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "v1/cgroup.procs"), proc.pid);
    nx_terminate(&proc);
    /* dinit does not clean a pre-existing cgroup; the PID record stays. */
    (void)snprintf(path, sizeof(path), "%s/v1/cgroup.procs", root);
    NX_CHECK(access(path, F_OK) == 0);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_absolute_cgroup_root(void)
{
    char root[256];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgrootdir"));
    NX_CHECK(nx_tmp_write(root, "cgroup.procs", ""));
    NX_CHECK(nx_make_v2_fixture(root, "0::/manager\n", root, "/"));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/"), NX_OK);
    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "cgroup.procs"), proc.pid);
    nx_terminate(&proc);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_relative_single_hierarchy(void)
{
    char root[256];
    char path[512];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgrel"));
    NX_CHECK(nx_make_dir(root, "manager"));
    NX_CHECK(nx_make_dir(root, "manager/target"));
    NX_CHECK(nx_tmp_write(root, "manager/target/cgroup.procs", ""));
    NX_CHECK(nx_make_v2_fixture(root, "0::/manager\n", root, "/"));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "target"), NX_OK);
    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "manager/target/cgroup.procs"),
                 proc.pid);
    (void)snprintf(path, sizeof(path), "%s/manager/target/cgroup.procs", root);
    NX_CHECK(access(path, F_OK) == 0);
    NX_CHECK(access(path, W_OK) == 0);
    nx_terminate(&proc);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_v1_controller_path(void)
{
    char root[256];
    char mountinfo[1024];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgv1"));
    NX_CHECK(nx_make_dir(root, "cpu"));
    NX_CHECK(nx_make_dir(root, "cpu/target"));
    NX_CHECK(nx_tmp_write(root, "cpu/target/cgroup.procs", ""));
    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "40 25 0:30 / %s/cpu rw - cgroup cgroup rw,cpu,cpuacct\n",
                   root);
    NX_CHECK(nx_make_proc_fixture(root, "1:cpu,cpuacct:/manager\n", mountinfo));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/cpu,cpuacct/target"), NX_OK);
    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "cpu/target/cgroup.procs"),
                 proc.pid);
    nx_terminate(&proc);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_v1_controller_alias(void)
{
    char root[256];
    char mountinfo[1024];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgv1alias"));
    NX_CHECK(nx_make_dir(root, "cpu,cpuacct"));
    NX_CHECK(nx_make_dir(root, "cpu,cpuacct/target"));
    NX_CHECK(nx_tmp_write(root, "cpu,cpuacct/target/cgroup.procs", ""));
    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "40 25 0:30 / %s/cpu,cpuacct rw - cgroup cgroup rw,cpu,cpuacct\n",
                   root);
    NX_CHECK(nx_make_proc_fixture(root, "1:cpu,cpuacct:/manager\n", mountinfo));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    /* /cpu is the conventional controller alias even when the mountpoint is
     * the combined cpu,cpuacct directory. */
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/cpu/target"), NX_OK);
    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "cpu,cpuacct/target/cgroup.procs"),
                 proc.pid);
    nx_terminate(&proc);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_v1_relative_uses_associated_mount(void)
{
    char root[256];
    char mountinfo[2048];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgv1rel"));
    NX_CHECK(nx_make_dir(root, "cpu"));
    NX_CHECK(nx_make_dir(root, "cpu/target"));
    NX_CHECK(nx_make_dir(root, "other"));
    NX_CHECK(nx_tmp_write(root, "cpu/target/cgroup.procs", ""));
    /* Only the second mount is an ancestor of the manager's own membership
     * path. The first must not be offered as an alternative placement root. */
    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "40 25 0:30 /other %s/other rw - cgroup cgroup rw,cpu,cpuacct\n"
                   "41 25 0:31 /manager %s/cpu rw - cgroup cgroup rw,cpu,cpuacct\n",
                   root, root);
    NX_CHECK(nx_make_proc_fixture(root, "1:cpu,cpuacct:/manager\n", mountinfo));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "target"), NX_OK);
    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "cpu/target/cgroup.procs"),
                 proc.pid);
    nx_terminate(&proc);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_delegated_mount_root(void)
{
    char root[256];
    char mountpoint[512];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgroot"));
    NX_CHECK(nx_make_dir(root, "v2"));
    NX_CHECK(nx_make_dir(root, "v2/out"));
    NX_CHECK(nx_make_dir(root, "v2/manager"));
    NX_CHECK(nx_make_dir(root, "v2/manager/leaf"));
    NX_CHECK(nx_tmp_write(root, "v2/out/cgroup.procs", ""));
    NX_CHECK(nx_tmp_write(root, "v2/manager/leaf/cgroup.procs", ""));
    (void)snprintf(mountpoint, sizeof(mountpoint), "%s/v2", root);
    NX_CHECK(nx_make_v2_fixture(root, "0::/delegated/manager\n",
                                mountpoint, "/delegated"));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/delegated/out"), NX_OK);
    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "v2/out/cgroup.procs"), proc.pid);
    nx_terminate(&proc);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "leaf"), NX_OK);
    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "v2/manager/leaf/cgroup.procs"),
                 proc.pid);
    nx_terminate(&proc);
    /* /out is outside the exposed mount root and cannot be disambiguated. */
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/out"), NX_ERR_IO);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_dotdot_and_symlink_rejected(void)
{
    char root[256];
    char outside[512];
    char link[512];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgesc"));
    NX_CHECK(nx_make_dir(root, "v2"));
    NX_CHECK(nx_make_dir(root, "outside"));
    NX_CHECK(nx_make_dir(root, "symtarget"));
    NX_CHECK(nx_tmp_write(root, "outside/cgroup.procs", ""));
    NX_CHECK(nx_make_v2_fixture(root, "0::/manager\n", root, "/"));
    (void)snprintf(outside, sizeof(outside), "%s/outside", root);
    (void)snprintf(link, sizeof(link), "%s/v2/escape", root);
    NX_CHECK_INT(symlink(outside, link), 0);
    (void)snprintf(link, sizeof(link), "%s/symtarget/cgroup.procs", root);
    NX_CHECK_INT(symlink("/dev/null", link), 0);
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/../outside"), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "../outside"), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "./outside"), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/escape"), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/symtarget"), NX_ERR_IO);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_hybrid_absolute_prefers_v1_namespace(void)
{
    char root[256];
    char mountinfo[2048];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcghybabs"));
    NX_CHECK(nx_make_dir(root, "cpu"));
    NX_CHECK(nx_make_dir(root, "cpu/target"));
    NX_CHECK(nx_tmp_write(root, "cpu/target/cgroup.procs", ""));
    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "36 25 0:26 / %s rw - cgroup2 cgroup rw\n"
                   "40 25 0:30 / %s/cpu rw - cgroup cgroup rw,cpu,cpuacct\n",
                   root, root);
    NX_CHECK(nx_make_proc_fixture(root,
                   "1:cpu,cpuacct:/manager\n0::/manager\n", mountinfo));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/cpu,cpuacct/target"), NX_OK);
    NX_CHECK_INT((pid_t)nx_read_pid_file(root, "cpu/target/cgroup.procs"),
                 proc.pid);
    nx_terminate(&proc);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_hybrid_v1_root_mismatch_fails_closed(void)
{
    char root[256];
    char mountinfo[2048];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcghybridfail"));
    NX_CHECK(nx_make_dir(root, "cpu"));
    NX_CHECK(nx_make_dir(root, "cpu/out"));
    NX_CHECK(nx_tmp_write(root, "cpu/out/cgroup.procs", ""));
    /* The v2 tree has a same-looking cpu/out path, but /cpu/out names the v1
     * controller namespace and is outside that v1 mount's exposed root. It
     * must not fall through to v2. */
    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "36 25 0:26 / %s rw - cgroup2 cgroup rw\n"
                   "40 25 0:30 /delegated %s/cpu rw - cgroup cgroup rw,cpu,cpuacct\n",
                   root, root);
    NX_CHECK(nx_make_proc_fixture(root,
                   "1:cpu,cpuacct:/manager\n0::/manager\n", mountinfo));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/cpu/out"), NX_ERR_IO);
    NX_CHECK_INT(nx_read_pid_file(root, "cpu/out/cgroup.procs"), -1);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_hybrid_v1_membership_without_mount_fails_closed(void)
{
    char root[256];
    char mountinfo[1024];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcghybridnomount"));
    NX_CHECK(nx_make_dir(root, "cpu"));
    NX_CHECK(nx_make_dir(root, "cpu/out"));
    NX_CHECK(nx_tmp_write(root, "cpu/out/cgroup.procs", ""));
    /* Only cgroup2 is visible, but /proc/self/cgroup still declares a v1 cpu
     * hierarchy. /cpu/out names that v1 namespace and must not become v2. */
    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "36 25 0:26 / %s rw - cgroup2 cgroup rw\n", root);
    NX_CHECK(nx_make_proc_fixture(root,
                   "1:cpu,cpuacct:/manager\n0::/manager\n", mountinfo));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/cpu/out"), NX_ERR_IO);
    NX_CHECK_INT(nx_read_pid_file(root, "cpu/out/cgroup.procs"), -1);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_runtime_path_validation(void)
{
    char root[256];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgbadpath"));
    NX_CHECK(nx_make_dir(root, "a"));
    NX_CHECK(nx_tmp_write(root, "a/cgroup.procs", ""));
    NX_CHECK(nx_make_v2_fixture(root, "0::/manager\n", root, "/"));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/a//b"), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/a/"), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/a/./b"), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/a/../b"), NX_ERR_IO);
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/a\tb"), NX_ERR_IO);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_multiple_hierarchies_reject_relative(void)
{
    char root[256];
    char mountinfo[2048];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcghyb"));
    NX_CHECK(nx_make_dir(root, "cpu"));
    NX_CHECK(nx_make_dir(root, "cpu/target"));
    NX_CHECK(nx_make_dir(root, "manager"));
    NX_CHECK(nx_make_dir(root, "manager/target"));
    NX_CHECK(nx_tmp_write(root, "cpu/target/cgroup.procs", ""));
    NX_CHECK(nx_tmp_write(root, "manager/target/cgroup.procs", ""));
    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "36 25 0:26 / %s rw - cgroup2 cgroup rw\n"
                   "40 25 0:30 / %s/cpu rw - cgroup cgroup rw,cpu,cpuacct\n",
                   root, root);
    NX_CHECK(nx_make_proc_fixture(root,
                   "1:cpu,cpuacct:/manager\n0::/manager\n", mountinfo));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "target"), NX_ERR_IO);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_truncated_self_rejected(void)
{
    char root[256];
    char self[5000];
    nx_proc proc;
    nx_fd_plan plan;
    size_t used;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgtrunc"));
    used = (size_t)snprintf(self, sizeof(self), "0::/manager");
    while (used + 2u < sizeof(self)) {
        self[used++] = 'x';
    }
    self[used++] = '\n';
    self[used] = '\0';
    NX_CHECK(nx_make_v2_fixture(root, self, root, "/"));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/v1"), NX_ERR_IO);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_missing_existing_cgroup_fails_spawn(void)
{
    char root[256];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgmiss"));
    NX_CHECK(nx_make_v2_fixture(root, "0::/manager\n", root, "/"));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/absent"), NX_ERR_IO);
    NX_CHECK_INT(proc.pid, -1);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static int nx_fake_kill_eperm(pid_t pid, int sig)
{
    (void)pid;
    (void)sig;
    errno = EPERM;
    return -1;
}

static void nx_test_three_mount_choices_are_ambiguous(void)
{
    char root[256];
    char mountinfo[2048];
    nx_proc proc;
    nx_fd_plan plan;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgthree"));
    NX_CHECK(nx_make_dir(root, "a"));
    NX_CHECK(nx_make_dir(root, "b"));
    NX_CHECK(nx_make_dir(root, "c"));
    (void)snprintf(mountinfo, sizeof(mountinfo),
                   "36 25 0:26 / %s/a rw - cgroup2 cgroup rw\n"
                   "37 25 0:26 / %s/b rw - cgroup2 cgroup rw\n"
                   "38 25 0:26 / %s/c rw - cgroup2 cgroup rw\n",
                   root, root, root);
    NX_CHECK(nx_make_proc_fixture(root, "0::/manager\n", mountinfo));
    nx_proc_set_run_in_cgroup_test_root(root);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/missing"), NX_ERR_IO);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

static void nx_test_handshake_abort_with_unconfirmed_kill(void)
{
    char root[256];
    nx_proc proc;
    nx_fd_plan plan;
    int status;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "runcgabort"));
    NX_CHECK(nx_make_v2_fixture(root, "0::/manager\n", root, "/"));
    nx_proc_set_run_in_cgroup_test_root(root);
    nx_proc_set_spawn_abort_kill_hooks(nx_fake_kill_eperm, nx_fake_kill_eperm);
    memset(&plan, 0, sizeof(plan));
    NX_CHECK_INT(nx_proc_spawn_plan_cgroup("sleep 1", &proc, 1000, &plan, -1,
                                           "/absent"), NX_ERR_IO);
    nx_proc_set_spawn_abort_kill_hooks(NULL, NULL);
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 1);
    for (int i = 0; i < 20 && nx_proc_pending_cleanup_count() > 0; i++) {
        (void)nx_proc_pending_cleanup_step();
        nx_sleep_ms(2u);
    }
    NX_CHECK_INT(nx_proc_pending_cleanup_count(), 0);
    NX_CHECK_INT(waitpid(-1, &status, WNOHANG), -1);
    NX_CHECK_INT(errno, ECHILD);
    nx_proc_set_run_in_cgroup_test_root(NULL);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_absolute_existing_cgroup);
    NX_RUN(nx_test_absolute_cgroup_root);
    NX_RUN(nx_test_relative_single_hierarchy);
    NX_RUN(nx_test_v1_controller_path);
    NX_RUN(nx_test_v1_controller_alias);
    NX_RUN(nx_test_v1_relative_uses_associated_mount);
    NX_RUN(nx_test_hybrid_absolute_prefers_v1_namespace);
    NX_RUN(nx_test_hybrid_v1_root_mismatch_fails_closed);
    NX_RUN(nx_test_hybrid_v1_membership_without_mount_fails_closed);
    NX_RUN(nx_test_runtime_path_validation);
    NX_RUN(nx_test_delegated_mount_root);
    NX_RUN(nx_test_dotdot_and_symlink_rejected);
    NX_RUN(nx_test_multiple_hierarchies_reject_relative);
    NX_RUN(nx_test_truncated_self_rejected);
    NX_RUN(nx_test_missing_existing_cgroup_fails_spawn);
    NX_RUN(nx_test_three_mount_choices_are_ambiguous);
    NX_RUN(nx_test_handshake_abort_with_unconfirmed_kill);
    NX_TEST_END();
}
