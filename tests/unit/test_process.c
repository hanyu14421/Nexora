#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/process.h"
#include "../../src/service/manager_internal.h"
#include "../../src/service/process_internal.h"

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static void nx_test_exit_status(void)
{
    nx_proc proc;
    unsigned i;

    NX_CHECK_INT(nx_proc_spawn("exit 7", &proc, 1000), NX_OK);
    NX_CHECK(proc.active);
    for (i = 0; i < 200 && proc.active; i++) {
        (void)nx_proc_poll(&proc);
        sleep_ms(5);
    }
    NX_CHECK(!proc.active);
    NX_CHECK(proc.exited);
    NX_CHECK(!proc.signaled);
    NX_CHECK_INT(proc.code, 7);
    NX_CHECK(!nx_proc_group_alive(&proc));
    nx_proc_reap(&proc);
    NX_CHECK(proc.reaped);
}

static void nx_test_signal_and_group(void)
{
    nx_proc proc;
    unsigned i;

    NX_CHECK_INT(nx_proc_spawn("sleep 30", &proc, 1000), NX_OK);
    NX_CHECK(nx_proc_group_alive(&proc));
    NX_CHECK_INT(nx_proc_signal(&proc, SIGTERM), NX_OK);
    for (i = 0; i < 200 && proc.active; i++) {
        (void)nx_proc_poll(&proc);
        sleep_ms(5);
    }
    NX_CHECK(!proc.active);
    NX_CHECK(proc.exited);
    NX_CHECK(proc.signaled);
    NX_CHECK_INT(proc.signal, SIGTERM);
    for (i = 0; i < 400 && nx_proc_group_alive(&proc); i++) {
        sleep_ms(5);
    }
    NX_CHECK(!nx_proc_group_alive(&proc));
}

static pid_t spawn_outsider(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        sleep(30);
        _exit(0);
    }
    return pid;
}

static void nx_test_reaped_leader_pid_is_not_signaled(void)
{
    nx_proc proc;
    pid_t pid = spawn_outsider();
    int status = 0;

    NX_CHECK(pid > 0);
    nx_proc_init(&proc);
    proc.pid = pid;
    proc.active = false;
    proc.exited = true;
    proc.reaped = true;
    NX_CHECK(!nx_proc_group_alive(&proc));
    NX_CHECK_INT(nx_proc_signal(&proc, SIGTERM), NX_ERR_IO);
    NX_CHECK_INT(waitpid(pid, &status, WNOHANG), 0);
    (void)kill(pid, SIGTERM);
    NX_CHECK_INT(waitpid(pid, &status, 0), pid);
}

static void nx_test_pre_reap_leader_fallback_still_works(void)
{
    nx_proc proc;
    pid_t pid = spawn_outsider();
    int status = 0;

    NX_CHECK(pid > 0);
    nx_proc_init(&proc);
    proc.pid = pid;
    proc.active = true;
    proc.exited = false;
    NX_CHECK(nx_proc_group_alive(&proc));
    NX_CHECK_INT(nx_proc_signal(&proc, SIGKILL), NX_OK);
    NX_CHECK_INT(waitpid(pid, &status, 0), pid);
    NX_CHECK(WIFSIGNALED(status));
    NX_CHECK_INT(WTERMSIG(status), SIGKILL);
}

static void nx_test_leader_zombie_pins_group_until_confirmed(void)
{
    nx_proc proc;
    unsigned i;

    NX_CHECK_INT(nx_proc_spawn("sleep 30 & exit 0", &proc, 1000), NX_OK);
    for (i = 0; i < 200 && proc.active; i++) {
        (void)nx_proc_poll(&proc);
        sleep_ms(5);
    }
    NX_CHECK(!proc.active);
    NX_CHECK(proc.exited);
    NX_CHECK(!proc.reaped);
    NX_CHECK(nx_proc_group_alive(&proc));
    NX_CHECK_INT(nx_proc_signal(&proc, SIGKILL), NX_OK);
    for (i = 0; i < 200 && nx_proc_group_alive(&proc); i++) {
        sleep_ms(5);
    }
    NX_CHECK(!nx_proc_group_alive(&proc));
    nx_proc_reap(&proc);
    NX_CHECK(proc.reaped);
    NX_CHECK(!nx_proc_group_alive(&proc));
    nx_proc_reap(&proc);
    NX_CHECK(proc.reaped);
}

static volatile sig_atomic_t alarm_hit;

static void alarm_handler(int sig)
{
    (void)sig;
    alarm_hit = 1;
}

static void nx_test_reap_retries_eintr(void)
{
    struct sigaction old;
    struct sigaction act;
    struct itimerval timer;
    nx_proc proc;

    alarm_hit = 0;
    memset(&act, 0, sizeof(act));
    act.sa_handler = alarm_handler;
    (void)sigemptyset(&act.sa_mask);
    NX_CHECK_INT(sigaction(SIGALRM, &act, &old), 0);
    NX_CHECK_INT(nx_proc_spawn("sleep 0.2; exit 7", &proc, 1000), NX_OK);
    memset(&timer, 0, sizeof(timer));
    timer.it_value.tv_usec = 50000;
    NX_CHECK_INT(setitimer(ITIMER_REAL, &timer, NULL), 0);
    proc.exited = true;
    proc.active = false;
    nx_proc_reap(&proc);
    NX_CHECK(alarm_hit);
    NX_CHECK(proc.reaped);
    NX_CHECK(!proc.identity_lost);
    (void)sigaction(SIGALRM, &old, NULL);
}

static bool pid_dead_or_zombie(pid_t pid)
{
    char path[64];
    char buf[512];
    char *tail;
    FILE *f;

    (void)snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
    f = fopen(path, "r");
    if (f == NULL) {
        return errno == ESRCH || errno == ENOENT;
    }
    if (fgets(buf, sizeof(buf), f) == NULL) {
        (void)fclose(f);
        return errno == ESRCH || errno == ENOENT;
    }
    (void)fclose(f);
    tail = strrchr(buf, ')');
    if (tail == NULL || tail[1] != ' ') {
        return false;
    }
    return tail[2] == 'Z' || tail[2] == 'X';
}

static nx_error lose_identity_before_signal(nx_proc *proc, int sig)
{
    proc->reaped = true;
    return nx_proc_signal(proc, sig);
}

static void nx_test_identity_loss_between_check_and_signal(void)
{
    char path[96];
    char cmd[256];
    char buf[32];
    nx_proc proc;
    FILE *f;
    pid_t child = 0;
    unsigned i;

    (void)snprintf(path, sizeof(path), "/tmp/nx-pgid-%ld.pid", (long)getpid());
    (void)unlink(path);
    (void)snprintf(cmd, sizeof(cmd), "sleep 30 & echo $! > %s; exit 0", path);
    NX_CHECK_INT(nx_proc_spawn(cmd, &proc, 1000), NX_OK);
    for (i = 0; i < 200 && proc.active; i++) {
        (void)nx_proc_poll(&proc);
        sleep_ms(5);
    }
    NX_CHECK(!proc.active);
    NX_CHECK(nx_proc_group_alive(&proc));
    for (i = 0; i < 100; i++) {
        f = fopen(path, "r");
        if (f != NULL) {
            break;
        }
        sleep_ms(5);
    }
    NX_CHECK(f != NULL);
    if (f != NULL) {
        if (fgets(buf, sizeof(buf), f) != NULL) {
            child = (pid_t)strtol(buf, NULL, 10);
        }
        (void)fclose(f);
    }
    NX_CHECK(child > 0);
    nx_mgr_set_kill_hook(lose_identity_before_signal);
    NX_CHECK_INT(nx_mgr_kill_process_group(&proc), NX_ERR_IO);
    nx_mgr_set_kill_hook(NULL);
    NX_CHECK_INT(kill(child, 0), 0);
    (void)kill(-proc.pid, SIGKILL);
    for (i = 0; i < 200 && !pid_dead_or_zombie(child); i++) {
        sleep_ms(5);
    }
    NX_CHECK(pid_dead_or_zombie(child));
    (void)unlink(path);
}

static int scan_sequence;

static nx_proc_group_scan sequence_scan(pid_t pgid, pid_t exclude)
{
    (void)pgid;
    (void)exclude;
    scan_sequence++;
    if (scan_sequence == 1) {
        return NX_PROC_SCAN_EMPTY;
    }
    if (scan_sequence == 2) {
        return NX_PROC_SCAN_MEMBER;
    }
    return NX_PROC_SCAN_UNKNOWN;
}

static void nx_test_incomplete_scan_is_not_empty(void)
{
    nx_proc proc;
    unsigned i;

    nx_proc_set_cgroup_root("");
    NX_CHECK_INT(nx_proc_spawn("sleep 30 & exit 0", &proc, 1000), NX_OK);
    for (i = 0; i < 200 && proc.active; i++) {
        (void)nx_proc_poll(&proc);
        sleep_ms(5);
    }
    NX_CHECK(proc.exited);
    NX_CHECK(nx_proc_group_alive(&proc));
    scan_sequence = 0;
    nx_proc_set_scan_hook(sequence_scan);
    NX_CHECK(nx_proc_group_alive(&proc));
    NX_CHECK_INT(scan_sequence, 2);
    NX_CHECK(!proc.reaped);
    scan_sequence = 2;
    nx_proc_set_scan_hook(sequence_scan);
    NX_CHECK(nx_proc_group_alive(&proc));
    NX_CHECK_INT(scan_sequence, 3);
    NX_CHECK(!proc.reaped);
    nx_proc_set_scan_hook(NULL);
    NX_CHECK_INT(nx_proc_signal(&proc, SIGKILL), NX_OK);
    for (i = 0; i < 200 && nx_proc_group_alive(&proc); i++) {
        sleep_ms(5);
    }
    NX_CHECK(!nx_proc_group_alive(&proc));
    nx_proc_reap(&proc);
    NX_CHECK(proc.reaped);
    nx_proc_set_cgroup_root(NULL);
}

static nx_proc_group_scan migrated_member_scan(pid_t pgid, pid_t exclude)
{
    (void)pgid;
    (void)exclude;
    return NX_PROC_SCAN_MEMBER;
}

static void nx_test_cgroup_filesystem_contract(void)
{
    char root[160];
    char path[512];
    char kill_path[512];
    char events_path[512];
    char threads_path[512];
    char child[512];
    char child_file[540];
    const char *containment_path;
    struct nx_proc_containment *containment;
    nx_proc_group_quiescence state;
    FILE *f;

    NX_CHECK(nx_tmp_make(root, sizeof(root), "cgroup"));
    nx_proc_set_cgroup_root(root);
    containment = nx_proc_containment_create();
    NX_CHECK(containment != NULL);
    containment_path = nx_proc_containment_path(containment);
    NX_CHECK(containment_path != NULL);
    (void)snprintf(path, sizeof(path), "%s/cgroup.procs", containment_path);
    (void)snprintf(kill_path, sizeof(kill_path), "%s/cgroup.kill", containment_path);
    (void)snprintf(events_path, sizeof(events_path), "%s/cgroup.events", containment_path);
    (void)snprintf(threads_path, sizeof(threads_path), "%s/cgroup.threads", containment_path);

    NX_CHECK(nx_tmp_write(containment_path, "cgroup.procs", ""));
    NX_CHECK(nx_tmp_write(containment_path, "cgroup.threads", ""));
    NX_CHECK(nx_tmp_write(containment_path, "cgroup.events", "populated 0\n"));
    NX_CHECK_INT(nx_proc_containment_attach(containment, getpid()), NX_OK);
    NX_CHECK_INT(nx_proc_containment_state(containment, getpid()),
                 NX_PROC_GROUP_EMPTY_BEST_EFFORT);
    NX_CHECK(nx_tmp_write(containment_path, "cgroup.events", "populated 1\n"));
    NX_CHECK_INT(nx_proc_containment_state(containment, getpid()),
                 NX_PROC_GROUP_UNKNOWN);
    NX_CHECK(nx_tmp_write(containment_path, "cgroup.events", "populated 2\n"));
    NX_CHECK_INT(nx_proc_containment_state(containment, getpid()),
                 NX_PROC_GROUP_UNKNOWN);
    NX_CHECK_INT(remove(events_path), 0);
    NX_CHECK_INT(nx_proc_containment_state(containment, getpid()),
                 NX_PROC_GROUP_UNKNOWN);
    NX_CHECK(nx_tmp_write(containment_path, "cgroup.events", "populated 0\n"));

    {
        char text[64];
        (void)snprintf(text, sizeof(text), "%ld\n", (long)getpid());
        NX_CHECK(nx_tmp_write(containment_path, "cgroup.procs", text));
        (void)snprintf(text, sizeof(text), "%ld\n1\n", (long)getpid());
        NX_CHECK(nx_tmp_write(containment_path, "cgroup.threads", text));
        state = nx_proc_containment_state(containment, getpid());
        NX_CHECK_INT(state, NX_PROC_GROUP_LIVE);
        NX_CHECK(nx_tmp_write(containment_path, "cgroup.threads", ""));
    }

    {
        char text[64];
        (void)snprintf(text, sizeof(text), "%ld\n1\n", (long)getpid());
        NX_CHECK(nx_tmp_write(containment_path, "cgroup.procs", text));
    }
    state = nx_proc_containment_state(containment, getpid());
    NX_CHECK_INT(state, NX_PROC_GROUP_LIVE);

    NX_CHECK_INT(remove(path), 0);
    NX_CHECK_INT(mkdir(path, 0700), 0);
    state = nx_proc_containment_state(containment, getpid());
    NX_CHECK_INT(state, NX_PROC_GROUP_UNKNOWN);
    NX_CHECK_INT(rmdir(path), 0);

    NX_CHECK(nx_tmp_write(containment_path, "cgroup.procs", ""));
    (void)snprintf(child, sizeof(child), "%s/nested", containment_path);
    NX_CHECK_INT(mkdir(child, 0700), 0);
    (void)snprintf(child_file, sizeof(child_file), "%s/cgroup.procs", child);
    (void)snprintf(path, sizeof(path), "%s/cgroup.procs", containment_path);
    f = fopen(child_file, "w");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        (void)fclose(f);
    }
    (void)snprintf(child_file, sizeof(child_file), "%s/cgroup.threads", child);
    f = fopen(child_file, "w");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        (void)fclose(f);
    }
    (void)snprintf(child_file, sizeof(child_file), "%s/cgroup.events", child);
    f = fopen(child_file, "w");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        (void)fputs("populated 1\n", f);
        (void)fclose(f);
    }
    state = nx_proc_containment_state(containment, getpid());
    NX_CHECK_INT(state, NX_PROC_GROUP_UNKNOWN);
    NX_CHECK_INT(nx_proc_containment_destroy(containment), NX_ERR_IO);
    /* A failed destroy retains the path/object for retry. */
    NX_CHECK_STR(containment_path, nx_proc_containment_path(containment));
    (void)snprintf(child_file, sizeof(child_file), "%s/cgroup.procs", child);
    (void)remove(child_file);
    (void)snprintf(child_file, sizeof(child_file), "%s/cgroup.threads", child);
    (void)remove(child_file);
    (void)snprintf(child_file, sizeof(child_file), "%s/cgroup.events", child);
    (void)remove(child_file);
    NX_CHECK_INT(rmdir(child), 0);

    {
        nx_proc proc;

        /* Simulate a service that migrated out of the private cgroup but
         * kept the original PGID: the empty cgroup must not short-circuit
         * the cooperative /proc cross-check. */
        nx_proc_init(&proc);
        proc.pid = 999999;
        proc.exited = true;
        proc.containment = containment;
        nx_proc_set_scan_hook(migrated_member_scan);
        NX_CHECK_INT(nx_proc_group_state(&proc), NX_PROC_GROUP_UNKNOWN);
        nx_proc_set_scan_hook(NULL);
        proc.containment = NULL;
    }

    {
        nx_proc proc;
        char text[64];

        /* A reaped leader is not enough to call the tree empty while a
         * retained containment still has live descendants. */
        (void)snprintf(text, sizeof(text), "424242\n");
        NX_CHECK(nx_tmp_write(containment_path, "cgroup.procs", text));
        NX_CHECK(nx_tmp_write(containment_path, "cgroup.events", "populated 0\n"));
        nx_proc_init(&proc);
        proc.pid = 999999;
        proc.exited = true;
        proc.reaped = true;
        proc.identity_lost = false;
        proc.containment = containment;
        NX_CHECK_INT(nx_proc_group_state(&proc), NX_PROC_GROUP_LIVE);
        proc.containment = NULL;
        NX_CHECK(nx_tmp_write(containment_path, "cgroup.procs", ""));
        NX_CHECK(nx_tmp_write(containment_path, "cgroup.events", "populated 0\n"));
    }

    NX_CHECK(nx_tmp_write(containment_path, "cgroup.kill", ""));
    NX_CHECK_INT(nx_proc_containment_kill(containment), NX_OK);
    {
        nx_proc proc;

        nx_proc_init(&proc);
        proc.pid = getpid();
        proc.reaped = true;
        proc.identity_lost = true;
        proc.containment = containment;
        NX_CHECK_INT(nx_proc_signal(&proc, SIGTERM), NX_ERR_IO);
        NX_CHECK_INT(nx_proc_signal(&proc, SIGKILL), NX_OK);
        proc.containment = NULL;
    }
    {
        nx_proc proc;

        nx_proc_init(&proc);
        proc.pid = 999999;
        proc.active = true;
        proc.containment = containment;
        /* Must route SIGKILL through cgroup.kill, not kill(-999999). */
        NX_CHECK_INT(nx_proc_signal(&proc, SIGKILL), NX_OK);
        proc.containment = NULL;
    }
    f = fopen(kill_path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        char buf[8] = {0};
        NX_CHECK(fgets(buf, sizeof(buf), f) != NULL);
        NX_CHECK_STR(buf, "1");
        (void)fclose(f);
    }

    (void)remove(kill_path);
    (void)remove(events_path);
    (void)remove(threads_path);
    (void)remove(path);
    nx_proc_containment_destroy(containment);
    (void)rmdir(root);
    nx_proc_set_cgroup_root(NULL);
}

static volatile pid_t late_child;
static volatile bool late_observer_armed;
static int late_pipe[2];

static void late_member_observer(pid_t pgid, pid_t exclude,
                                 nx_proc_group_scan result, unsigned pass)
{
    pid_t pid;
    char token = 0;

    (void)exclude;
    if (pass != 1u || result != NX_PROC_SCAN_EMPTY || !late_observer_armed) {
        return;
    }
    late_observer_armed = false;
    pid = fork();
    if (pid == 0) {
        if (setpgid(0, pgid) != 0) {
            _exit(2);
        }
        if (write(late_pipe[1], "x", 1) != 1) {
            _exit(3);
        }
        sleep(30);
        _exit(0);
    }
    if (pid > 0 && read(late_pipe[0], &token, 1) == 1 && token == 'x') {
        late_child = pid;
    }
}

static void nx_test_real_fork_after_scan_is_observed(void)
{
    nx_proc proc;
    nx_proc_group_quiescence state;
    unsigned i;
    int status = 0;
    pid_t child;

    nx_proc_set_cgroup_root("");
    NX_REQUIRE_INT(pipe(late_pipe), 0);
    late_child = 0;
    late_observer_armed = true;
    NX_CHECK_INT(nx_proc_spawn("exit 0", &proc, 1000), NX_OK);
    for (i = 0; i < 200 && proc.active; i++) {
        (void)nx_proc_poll(&proc);
        sleep_ms(5);
    }
    NX_CHECK(proc.exited);
    nx_proc_set_scan_observer(late_member_observer);
    NX_CHECK(nx_proc_group_alive(&proc));
    child = late_child;
    NX_CHECK(child > 0);
    NX_CHECK(!proc.reaped);
    nx_proc_set_scan_observer(NULL);
    state = nx_proc_group_state(&proc);
    NX_CHECK_INT(state, NX_PROC_GROUP_UNKNOWN);
    NX_CHECK_INT(kill(-proc.pid, SIGKILL), 0);
    NX_CHECK_INT(waitpid(child, &status, 0), child);
    for (i = 0; i < 400 && nx_proc_group_alive(&proc); i++) {
        sleep_ms(5);
    }
    NX_CHECK(!nx_proc_group_alive(&proc));
    state = nx_proc_group_state(&proc);
    NX_CHECK_INT(state, NX_PROC_GROUP_EMPTY_BEST_EFFORT);
    nx_proc_reap(&proc);
    NX_CHECK(proc.reaped);
    (void)close(late_pipe[0]);
    (void)close(late_pipe[1]);
    nx_proc_set_cgroup_root(NULL);
}

static void nx_test_invalid_arguments(void)
{
    nx_proc proc;

    NX_CHECK_INT(nx_proc_spawn("", &proc, 1000), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_proc_spawn(NULL, &proc, 1000), NX_ERR_INVALID_ARGUMENT);
    nx_proc_init(&proc);
    NX_CHECK_INT(nx_proc_signal(&proc, SIGTERM), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(!nx_proc_poll(&proc));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_exit_status);
    NX_RUN(nx_test_signal_and_group);
    NX_RUN(nx_test_reaped_leader_pid_is_not_signaled);
    NX_RUN(nx_test_pre_reap_leader_fallback_still_works);
    NX_RUN(nx_test_leader_zombie_pins_group_until_confirmed);
    NX_RUN(nx_test_identity_loss_between_check_and_signal);
    NX_RUN(nx_test_reap_retries_eintr);
    NX_RUN(nx_test_incomplete_scan_is_not_empty);
    NX_RUN(nx_test_cgroup_filesystem_contract);
    NX_RUN(nx_test_real_fork_after_scan_is_observed);
    NX_RUN(nx_test_invalid_arguments);
    NX_TEST_END();
}
