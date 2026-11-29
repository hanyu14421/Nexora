/* End-to-end linkage test: `nx ctl` must drive a real nx-runtime through its
 * NXIPC/1 control socket, and the runtime must remain the lifecycle owner. */
#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef NX_CLI
#define NX_CLI "nx"
#endif
#ifndef NX_RUNTIME
#define NX_RUNTIME "nx-runtime"
#endif
#ifndef NX_MONITOR
#define NX_MONITOR "nx-monitor"
#endif
#ifndef NX_POWEROFF
#define NX_POWEROFF "poweroff"
#endif

static void wait_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static int write_web(const char *root)
{
    return nx_tmp_write(root, "web.service",
                        "[Unit]\nDescription=web\n[Lifecycle]\nKind=internal\nReady=immediate\n");
}

static int write_slow(const char *root)
{
    return nx_tmp_write(root, "slow.service",
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'sleep 1'\nTimeoutStartSec=3\n");
}

static int write_stubborn(const char *root)
{
    return nx_tmp_write(root, "stubborn.service",
                        "[Lifecycle]\nKind=process\nReady=exec\n[Service]\n"
                        "ExecStart=/bin/sh -c 'trap \"\" TERM; sleep 30'\n"
                        "TimeoutStopSec=2\n");
}

static int wait_for_path(const char *path, unsigned tries)
{
    unsigned i;

    for (i = 0; i < tries; i++) {
        if (access(path, F_OK) == 0) {
            return 1;
        }
        wait_ms(100);
    }
    return 0;
}

static pid_t start_runtime(const char *root, const char *state)
{
    pid_t pid = fork();

    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        char unit_arg[320];
        char state_arg[384];

        (void)snprintf(unit_arg, sizeof(unit_arg), "--unit-dir=%s", root);
        (void)snprintf(state_arg, sizeof(state_arg), "--state-dir=%s", state);
        execl(NX_RUNTIME, "nx-runtime", unit_arg, state_arg, (char *)NULL);
        _exit(127);
    }
    return pid;
}

static void run_ctl_child(const char *control, const char *extra)
{
    char out_path[256];
    char command[1200];

    (void)snprintf(out_path, sizeof(out_path), "/tmp/nx-ctl-async-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command), "%s ctl --control=%s %s > %s 2>&1", NX_CLI,
                   control, extra, out_path);
    if (fork() == 0) {
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
}

static int run_ctl(const char *control, const char *extra, char *out, size_t cap)
{
    char command[1024];
    char path[256];
    FILE *f;
    int status;
    size_t n = 0;

    (void)snprintf(path, sizeof(path), "/tmp/nx-ctl-out-%ld.txt", (long)getpid());
    if (extra == NULL) {
        (void)snprintf(command, sizeof(command),
                       "%s ctl --control=%s > %s 2>&1", NX_CLI, control, path);
    } else {
        (void)snprintf(command, sizeof(command),
                       "%s ctl --control=%s %s > %s 2>&1", NX_CLI, control, extra, path);
    }
    status = system(command);
    f = fopen(path, "r");
    if (f != NULL) {
        n = fread(out, 1, cap - 1u, f);
        (void)fclose(f);
    }
    out[n] = '\0';
    (void)remove(path);
    if (status == -1) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -2;
}

static int compose_command(char *out, size_t cap, const char *tool,
                           const char *args, const char *file)
{
    size_t tool_len = strlen(tool);
    size_t args_len = strlen(args);
    size_t file_len = strlen(file);
    size_t pos = 0;

    if (tool_len + 1u + args_len + 3u + file_len + 5u + 1u > cap) {
        return 0;
    }
    memcpy(out + pos, tool, tool_len);
    pos += tool_len;
    out[pos++] = ' ';
    memcpy(out + pos, args, args_len);
    pos += args_len;
    memcpy(out + pos, " > ", 3u);
    pos += 3u;
    memcpy(out + pos, file, file_len);
    pos += file_len;
    memcpy(out + pos, " 2>&1", 5u);
    pos += 5u;
    out[pos] = '\0';
    return 1;
}

static int run_monitor(const char *args, char *out, size_t cap)
{
    char command[1024];
    char path[256];
    FILE *f;
    int status;
    size_t n = 0;

    (void)snprintf(path, sizeof(path), "/tmp/nx-mon-out-%ld.txt", (long)getpid());
    if (!compose_command(command, sizeof(command), NX_MONITOR, args, path)) {
        return -1;
    }
    status = system(command);
    f = fopen(path, "r");
    if (f != NULL) {
        n = fread(out, 1, cap - 1u, f);
        (void)fclose(f);
    }
    out[n] = '\0';
    (void)remove(path);
    if (status == -1) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -2;
}

static int run_nx(const char *args, char *out, size_t cap)
{
    char command[1024];
    char path[256];
    FILE *f;
    int status;
    size_t n = 0;

    (void)snprintf(path, sizeof(path), "/tmp/nx-ctl-out-%ld.txt", (long)getpid());
    if (!compose_command(command, sizeof(command), NX_CLI, args, path)) {
        return -1;
    }
    status = system(command);
    f = fopen(path, "r");
    if (f != NULL) {
        n = fread(out, 1, cap - 1u, f);
        (void)fclose(f);
    }
    out[n] = '\0';
    (void)remove(path);
    if (status == -1) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -2;
}

static int run_poweroff_alias(const char *control, char *out, size_t cap)
{
    char command[1024];
    char path[256];
    FILE *f;
    int status;
    size_t n = 0;

    (void)snprintf(path, sizeof(path), "/tmp/nx-poweroff-out-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command), "%s --control=%s > %s 2>&1",
                   NX_POWEROFF, control, path);
    status = system(command);
    f = fopen(path, "r");
    if (f != NULL) {
        n = fread(out, 1, cap - 1u, f);
        (void)fclose(f);
    }
    out[n] = '\0';
    (void)remove(path);
    if (status == -1) {
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -2;
}

static void nx_test_shutdown_alias_drives_runtime(void)
{
    char root[256];
    char state[320];
    char control[384];
    char out[2048];
    pid_t pid;
    int i;
    int st = 0;

    if (!nx_tmp_make(root, sizeof(root), "nx-poweroff")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(write_web(root));
    NX_CHECK(mkdir(state, 0700) == 0 || access(state, F_OK) == 0);
    pid = start_runtime(root, state);
    NX_CHECK(pid > 0);
    if (pid <= 0) {
        return;
    }
    if (!wait_for_path(control, 50)) {
        NX_CHECK(false);
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, NULL, 0);
        return;
    }
    NX_CHECK_INT(run_poweroff_alias(control, out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "OK shutdown") != NULL);
    NX_CHECK(strstr(out, "action=poweroff") != NULL);
    for (i = 0; i < 30; i++) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid || (r < 0 && access(control, F_OK) != 0)) {
            return;
        }
        wait_ms(100);
    }
    (void)kill(pid, SIGTERM);
    (void)waitpid(pid, NULL, 0);
}

static void nx_test_ctl_drives_runtime(void)
{
    char root[256];
    char state[320];
    char control[384];
    char out[2048];
    char args[768];
    pid_t pid;

    if (!nx_tmp_make(root, sizeof(root), "nx-ctl")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(write_web(root));
    NX_CHECK(write_slow(root));
    NX_CHECK(write_stubborn(root));
    NX_CHECK(mkdir(state, 0700) == 0 || access(state, F_OK) == 0);
    pid = start_runtime(root, state);
    NX_CHECK(pid > 0);
    if (pid <= 0) {
        return;
    }
    if (!wait_for_path(control, 50)) {
        NX_CHECK(false);
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, NULL, 0);
        return;
    }

    NX_CHECK_INT(run_ctl(control, "ping", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "OK pong") != NULL);
    NX_CHECK_INT(run_ctl(control, "list", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "SVC name=web state=stopped") != NULL);
    NX_CHECK_INT(run_ctl(control, "start web", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "state=running") != NULL);
    NX_CHECK_INT(run_ctl(control, "status web", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "state=running") != NULL);
    NX_CHECK(strstr(out, "reason=\"ready (no process)\"") != NULL);
    {
        struct timespec before;
        struct timespec after;
        long elapsed_ms;
        int starter_status = 0;

        run_ctl_child(control, "start slow");
        wait_ms(100);
        (void)clock_gettime(CLOCK_MONOTONIC, &before);
        NX_CHECK_INT(run_ctl(control, "ping", out, sizeof(out)), 0);
        (void)clock_gettime(CLOCK_MONOTONIC, &after);
        elapsed_ms = (after.tv_sec - before.tv_sec) * 1000L +
                     (after.tv_nsec - before.tv_nsec) / 1000000L;
        NX_CHECK(elapsed_ms < 500);
        NX_CHECK_INT(run_ctl(control, "status slow", out, sizeof(out)), 0);
        NX_CHECK(strstr(out, "state=starting") != NULL ||
                 strstr(out, "state=running") != NULL);
        while (waitpid(-1, &starter_status, WNOHANG) == 0) {
            wait_ms(20);
        }
        NX_CHECK(WIFEXITED(starter_status) && WEXITSTATUS(starter_status) == 0);
        NX_CHECK_INT(run_ctl(control, "status slow", out, sizeof(out)), 0);
        NX_CHECK(strstr(out, "state=running") != NULL);
        NX_CHECK_INT(run_ctl(control, "stop slow", out, sizeof(out)), 0);
    }
    NX_CHECK_INT(run_ctl(control, "start stubborn", out, sizeof(out)), 0);
    {
        struct timespec before;
        struct timespec after;
        long elapsed_ms;
        int stopper_status = 0;

        run_ctl_child(control, "stop stubborn");
        wait_ms(100);
        (void)clock_gettime(CLOCK_MONOTONIC, &before);
        NX_CHECK_INT(run_ctl(control, "ping", out, sizeof(out)), 0);
        (void)clock_gettime(CLOCK_MONOTONIC, &after);
        elapsed_ms = (after.tv_sec - before.tv_sec) * 1000L +
                     (after.tv_nsec - before.tv_nsec) / 1000000L;
        NX_CHECK(elapsed_ms < 500);
        while (waitpid(-1, &stopper_status, WNOHANG) == 0) {
            wait_ms(20);
        }
        NX_CHECK(WIFEXITED(stopper_status) && WEXITSTATUS(stopper_status) == 0);
        NX_CHECK_INT(run_ctl(control, "status stubborn", out, sizeof(out)), 0);
        NX_CHECK(strstr(out, "state=stopped") != NULL);
    }
    NX_CHECK_INT(run_ctl(control, "stop web", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "state=stopped") != NULL);
    NX_CHECK_INT(run_ctl(control, "status ghost", out, sizeof(out)), 1);
    NX_CHECK(strstr(out, "ERR not-found") != NULL);
    NX_CHECK_INT(run_ctl(control, "--once subscribe since=0", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "EVENT seq=") != NULL);
    (void)snprintf(args, sizeof(args), "--state-dir=%s --once since=0", state);
    NX_CHECK_INT(run_monitor(args, out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "EVENT seq=") != NULL);
    (void)snprintf(args, sizeof(args), "start web");
    NX_CHECK_INT(run_monitor(args, out, sizeof(out)), 2);
    NX_CHECK(strstr(out, "unexpected argument") != NULL);
    (void)snprintf(args, sizeof(args), "logs --state-dir=%s -n 200", state);
    NX_CHECK_INT(run_nx(args, out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "runtime started") != NULL);
    NX_CHECK_INT(run_ctl(control, "restart web", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "state=running") != NULL);

    NX_CHECK_INT(run_ctl(control, "shutdown poweroff", out, sizeof(out)), 0);
    NX_CHECK(strstr(out, "OK shutdown") != NULL);
    {
        int i;
        int st = 0;
        for (i = 0; i < 30; i++) {
            pid_t r = waitpid(pid, &st, WNOHANG);
            if (r == pid || (r < 0 && access(control, F_OK) != 0)) {
                return;
            }
            wait_ms(100);
        }
    }
    (void)kill(pid, SIGTERM);
    (void)kill(pid, SIGKILL);
    (void)waitpid(pid, NULL, 0);
}

static void nx_test_ctl_bad_invocation(void)
{
    char out[512];

    NX_CHECK_INT(run_ctl("/nonexistent/control.sock", "ping", out, sizeof(out)), 1);
    NX_CHECK(strstr(out, "connect:") != NULL);
    NX_CHECK_INT(run_ctl("/nonexistent/control.sock", "start web", out, sizeof(out)), 1);
    NX_CHECK_INT(run_ctl("/nonexistent/control.sock", "shutdown bogus", out, sizeof(out)), 2);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_ctl_drives_runtime);
    NX_RUN(nx_test_shutdown_alias_drives_runtime);
    NX_RUN(nx_test_ctl_bad_invocation);
    NX_TEST_END();
}
