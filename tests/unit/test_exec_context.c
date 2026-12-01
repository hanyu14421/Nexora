#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/process.h"

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static int wait_proc(nx_proc *proc)
{
    unsigned i;

    /* Keep polling while the leader is alive or its group still has members.
     * A fixed two-stage wait could exhaust the first budget and then never
     * poll again, reporting a live process even after it exited. */
    for (i = 0; i < 2000; i++) {
        if (proc->active) {
            (void)nx_proc_poll(proc);
        }
        if (!proc->active && !nx_proc_group_alive(proc)) {
            return 1;
        }
        sleep_ms(5);
    }
    return !proc->active && !nx_proc_group_alive(proc);
}

static int read_text(const char *path, char *out, size_t cap)
{
    FILE *fp = fopen(path, "r");
    size_t n;

    if (fp == NULL) {
        return 0;
    }
    n = fread(out, 1, cap - 1, fp);
    fclose(fp);
    out[n] = '\0';
    return 1;
}

static void nx_test_context_is_applied_before_exec(void)
{
    char dir[256];
    char result[384];
    char body[512];
    char text[512];
    const char *env[] = {"FOO=child", "BAR=second"};
    nx_fd_plan plan;
    nx_proc_spawn_options options;
    nx_proc proc;

    if (!nx_tmp_make(dir, sizeof(dir), "ctx")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "marker", ""));
    (void)snprintf(result, sizeof(result), "%s/result.txt", dir);
    (void)snprintf(body, sizeof(body),
                   "printf '%%s|%%s|%%s|%%s' \"$FOO\" \"$BAR\" \"$PWD\" \"$(umask)\" > '%s'",
                   result);
    memset(&plan, 0, sizeof(plan));
    memset(&options, 0, sizeof(options));
    options.environment[0] = env[0];
    options.environment[1] = env[1];
    options.environment_count = 2;
    options.working_directory = dir;
    options.has_umask = true;
    options.umask = 0027u;
    NX_CHECK_INT(nx_proc_spawn_plan_options(body, &proc, 1000, &plan, -1, NULL, &options), NX_OK);
    NX_CHECK(wait_proc(&proc));
    NX_CHECK_INT(proc.code, 0);
    nx_proc_reap(&proc);
    NX_CHECK(proc.reaped);
    NX_CHECK(read_text(result, text, sizeof(text)));
    NX_CHECK(strstr(text, "child|second|") == text);
    NX_CHECK(strstr(text, dir) != NULL);
    NX_CHECK(strstr(text, "|0027") != NULL);
}

static void nx_test_context_failures_do_not_start(void)
{
    char dir[256];
    char missing[384];
    nx_fd_plan plan;
    nx_proc_spawn_options options;
    nx_proc proc;
    const char *bad_env[] = {"LISTEN_FDS=1"};
    size_t i;

    if (!nx_tmp_make(dir, sizeof(dir), "ctxfail")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "marker", ""));
    (void)snprintf(missing, sizeof(missing), "%s/does-not-exist", dir);
    memset(&plan, 0, sizeof(plan));
    memset(&options, 0, sizeof(options));
    options.working_directory = missing;
    NX_CHECK_INT(nx_proc_spawn_plan_options("/bin/true", &proc, 1000, &plan, -1, NULL,
                                            &options), NX_ERR_IO);

    memset(&options, 0, sizeof(options));
    options.environment[0] = bad_env[0];
    options.environment_count = 1;
    NX_CHECK_INT(nx_proc_spawn_plan_options("/bin/true", &proc, 1000, &plan, -1, NULL,
                                            &options), NX_ERR_IO);

    memset(&options, 0, sizeof(options));
    options.working_directory = "relative-dir";
    NX_CHECK_INT(nx_proc_spawn_plan_options("/bin/true", &proc, 1000, &plan, -1, NULL,
                                            &options), NX_ERR_IO);

    memset(&options, 0, sizeof(options));
    options.environment[0] = "1BAD=x";
    options.environment_count = 1;
    NX_CHECK_INT(nx_proc_spawn_plan_options("/bin/true", &proc, 1000, &plan, -1, NULL,
                                            &options), NX_ERR_IO);

    memset(&options, 0, sizeof(options));
    options.has_umask = true;
    options.umask = 999u;
    NX_CHECK_INT(nx_proc_spawn_plan_options("/bin/true", &proc, 1000, &plan, -1, NULL,
                                            &options), NX_ERR_IO);

    memset(&options, 0, sizeof(options));
    for (i = 0; i < NX_PROC_ENV_MAX; i++) {
        options.environment[i] = "A=1";
    }
    options.environment_count = NX_PROC_ENV_MAX + 1u;
    NX_CHECK_INT(nx_proc_spawn_plan_options("/bin/true", &proc, 1000, &plan, -1, NULL,
                                            &options), NX_ERR_IO);
}

static void nx_test_null_options_preserve_defaults(void)
{
    char dir[256];
    char result[384];
    char text[128];
    nx_proc proc;

    if (!nx_tmp_make(dir, sizeof(dir), "ctxdefault")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "marker", ""));
    (void)snprintf(result, sizeof(result), "%s/default.txt", dir);
    {
        char body[512];
        (void)snprintf(body, sizeof(body), "printf '%%s' \"$UNSET_VALUE\" > '%s'", result);
        NX_CHECK_INT(nx_proc_spawn(body, &proc, 1000), NX_OK);
    }
    NX_CHECK(wait_proc(&proc));
    NX_CHECK_INT(proc.code, 0);
    nx_proc_reap(&proc);
    NX_CHECK(read_text(result, text, sizeof(text)));
    NX_CHECK_STR(text, "");
}


static void nx_test_optional_working_directory(void)
{
    char dir[256];
    char result[384];
    char body[512];
    char text[128];
    nx_fd_plan plan;
    nx_proc_spawn_options options;
    nx_proc proc;

    if (!nx_tmp_make(dir, sizeof(dir), "optionalcwd")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(result, sizeof(result), "%s/pwd.txt", dir);
    (void)snprintf(body, sizeof(body), "pwd > '%s'", result);
    memset(&plan, 0, sizeof(plan));
    memset(&options, 0, sizeof(options));
    options.working_directory = "/definitely/not/a/real/nexora/cwd";
    options.working_directory_optional = true;
    NX_CHECK_INT(nx_proc_spawn_plan_options(body, &proc, 1000, &plan, -1, NULL, &options),
                 NX_OK);
    NX_CHECK(wait_proc(&proc));
    NX_CHECK_INT(proc.code, 0);
    nx_proc_reap(&proc);
    NX_CHECK(read_text(result, text, sizeof(text)));
    NX_CHECK(text[0] == '/');
}

static void nx_test_stale_listen_pid_is_cleared(void)
{
    char dir[256];
    char no_fd_result[384];
    char activation_result[384];
    char text[128];
    nx_fd_plan plan;
    nx_proc_spawn_options options;
    nx_proc proc;
    int pipe_fds[2];

    if (!nx_tmp_make(dir, sizeof(dir), "listenpid")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "marker", ""));
    NX_CHECK_INT(setenv("LISTEN_PID", "424242", 1), 0);
    NX_CHECK_INT(setenv("LISTEN_FDS", "9", 1), 0);
    NX_CHECK_INT(setenv("LISTEN_FDNAMES", "stale", 1), 0);
    (void)snprintf(no_fd_result, sizeof(no_fd_result), "%s/no-fd.txt", dir);
    memset(&plan, 0, sizeof(plan));
    memset(&options, 0, sizeof(options));
    {
        char body[512];
        (void)snprintf(body, sizeof(body),
                       "printf '%%s|%%s|%%s' \"${LISTEN_PID-unset}\" "
                       "\"${LISTEN_FDS-unset}\" \"${LISTEN_FDNAMES-unset}\" > '%s'",
                       no_fd_result);
        NX_CHECK_INT(nx_proc_spawn_plan_options(body, &proc, 1000, &plan, -1, NULL, &options),
                     NX_OK);
    }
    NX_CHECK(wait_proc(&proc));
    NX_CHECK_INT(proc.code, 0);
    nx_proc_reap(&proc);
    NX_CHECK(read_text(no_fd_result, text, sizeof(text)));
    NX_CHECK_STR(text, "unset|unset|unset");

    NX_REQUIRE_INT(pipe(pipe_fds), 0);
    memset(&plan, 0, sizeof(plan));
    plan.count = 1;
    plan.listen_count = 1;
    plan.export_env = true;
    plan.bindings[0].source_fd = pipe_fds[0];
    plan.bindings[0].target_fd = 3;
    plan.bindings[0].listen = true;
    (void)snprintf(plan.bindings[0].name, sizeof(plan.bindings[0].name), "demo");
    (void)snprintf(activation_result, sizeof(activation_result), "%s/activation.txt", dir);
    {
        char body[512];
        (void)snprintf(body, sizeof(body),
                       "printf '%%s|%%s|%%s' \"${LISTEN_PID-unset}\" "
                       "\"${LISTEN_FDS-unset}\" \"${LISTEN_FDNAMES-unset}\" > '%s'",
                       activation_result);
        NX_CHECK_INT(nx_proc_spawn_plan_options(body, &proc, 1000, &plan, -1, NULL, &options),
                     NX_OK);
    }
    (void)close(pipe_fds[0]);
    (void)close(pipe_fds[1]);
    NX_CHECK(wait_proc(&proc));
    NX_CHECK_INT(proc.code, 0);
    nx_proc_reap(&proc);
    NX_CHECK(read_text(activation_result, text, sizeof(text)));
    NX_CHECK_STR(text, "unset|1|demo");
    (void)unsetenv("LISTEN_PID");
    (void)unsetenv("LISTEN_FDS");
    (void)unsetenv("LISTEN_FDNAMES");
}

static void nx_test_explicit_empty_path_reaches_child(void)
{
    char dir[256];
    char result[384];
    char text[64];
    nx_fd_plan plan;
    nx_proc_spawn_options options;
    nx_proc proc;
    const char *env[] = {"PATH="};

    if (!nx_tmp_make(dir, sizeof(dir), "emptypath")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(dir, "marker", ""));
    (void)snprintf(result, sizeof(result), "%s/path.txt", dir);
    memset(&plan, 0, sizeof(plan));
    memset(&options, 0, sizeof(options));
    options.environment[0] = env[0];
    options.environment_count = 1;
    {
        char body[512];
        (void)snprintf(body, sizeof(body), "printf '%%s' \"$PATH\" > '%s'", result);
        NX_CHECK_INT(nx_proc_spawn_plan_options(body, &proc, 1000, &plan, -1, NULL, &options),
                     NX_OK);
    }
    NX_CHECK(wait_proc(&proc));
    NX_CHECK_INT(proc.code, 0);
    nx_proc_reap(&proc);
    NX_CHECK(read_text(result, text, sizeof(text)));
    NX_CHECK_STR(text, "");
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_context_is_applied_before_exec);
    NX_RUN(nx_test_optional_working_directory);
    NX_RUN(nx_test_context_failures_do_not_start);
    NX_RUN(nx_test_null_options_preserve_defaults);
    NX_RUN(nx_test_stale_listen_pid_is_cleared);
    NX_RUN(nx_test_explicit_empty_path_reaches_child);
    NX_TEST_END();
}
