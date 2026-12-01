#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

static int write_units(const char *root, bool failing, unsigned timeout_sec)
{
    char socket_body[2048];
    char script[512];
    char pre[320];
    char post[320];
    char stoppre[320];
    char stoppost[320];
    char timeout[64] = "";

    if (!nx_tmp_write(root, "app.service",
                      "[Service]\nType=simple\nExecStart=/bin/true\n")) {
        return 0;
    }
    (void)snprintf(pre, sizeof(pre), "%s/pre", root);
    (void)snprintf(post, sizeof(post), "%s/post", root);
    (void)snprintf(stoppre, sizeof(stoppre), "%s/stoppre", root);
    (void)snprintf(stoppost, sizeof(stoppost), "%s/stoppost", root);
    if (timeout_sec != 0) {
        (void)snprintf(timeout, sizeof(timeout), "TimeoutStartSec=%u\n", timeout_sec);
    }
    (void)snprintf(script, sizeof(script),
                   "/bin/sh -c 'printf x > %s'", pre);
    (void)snprintf(socket_body, sizeof(socket_body),
                   "[Socket]\nListenStream=%s/app.sock\nService=app\n"
                   "ExecStartPre=%s\nExecStartPost=/bin/sh -c 'printf x > %s'\n"
                   "ExecStopPre=/bin/sh -c 'printf x > %s'\n"
                   "ExecStopPost=/bin/sh -c 'printf x > %s'\n%s",
                   root, failing ? "/bin/false" : script, post, stoppre, stoppost,
                   timeout);
    return nx_tmp_write(root, "app.socket", socket_body);
}

static nx_error start_runtime(nx_runtime *runtime, const char *root, const char *state,
                              const char *control);

static int helper_write_argv0(const char *path, const char *argv0)
{
    FILE *f = fopen(path, "w");

    if (f == NULL) {
        return 0;
    }
    (void)fprintf(f, "%s", argv0);
    (void)fclose(f);
    return 1;
}

static void nx_test_socket_exec_prefixes(void)
{
    char root[256];
    char state[320];
    char control[384];
    char socket_body[2048];
    char argv0[320];
    char post[320];
    char exe[512];
    char text[128];
    ssize_t n;
    nx_runtime runtime;
    FILE *f;

    if (!nx_tmp_make(root, sizeof(root), "sockexecprefix")) {
        NX_CHECK(false);
        return;
    }
    n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    NX_REQUIRE(n > 0);
    exe[n] = '\0';
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    (void)snprintf(argv0, sizeof(argv0), "%s/argv0", root);
    (void)snprintf(post, sizeof(post), "%s/colon", root);
    NX_REQUIRE(nx_tmp_write(root, "app.service",
                            "[Service]\nType=simple\nExecStart=/bin/true\n"));
    (void)snprintf(socket_body, sizeof(socket_body),
                   "[Socket]\nListenStream=%s/app.sock\nService=app\n"
                   "ExecStartPre=@%s custom0 --write-argv0 %s\n"
                   "ExecStartPost=:printf '%%s\\n' \"$HOME\" > %s\n",
                   root, exe, argv0, post);
    NX_REQUIRE(nx_tmp_write(root, "app.socket", socket_body));
    NX_REQUIRE_INT(start_runtime(&runtime, root, state, control), NX_OK);
    f = fopen(argv0, "r");
    NX_REQUIRE(f != NULL);
    NX_REQUIRE(fgets(text, sizeof(text), f) != NULL);
    (void)fclose(f);
    NX_CHECK_STR(text, "custom0");
    f = fopen(post, "r");
    NX_REQUIRE(f != NULL);
    NX_REQUIRE(fgets(text, sizeof(text), f) != NULL);
    (void)fclose(f);
    NX_CHECK_STR(text, "$HOME\n");
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static bool marker(const char *root, const char *name)
{
    char path[384];

    (void)snprintf(path, sizeof(path), "%s/%s", root, name);
    return access(path, F_OK) == 0;
}

static nx_error start_runtime(nx_runtime *runtime, const char *root, const char *state,
                              const char *control)
{
    nx_runtime_init(runtime);
    {
        nx_error err = nx_runtime_load(runtime, root, state, "none", control);
        if (err != NX_OK) {
            return err;
        }
    }
    return nx_runtime_start(runtime);
}

static void nx_test_socket_exec_order(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "sockexec")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_REQUIRE(write_units(root, false, 0));
    {
        nx_error err = start_runtime(&runtime, root, state, control);

        if (err != NX_OK) {
            (void)fprintf(stderr, "start error %d: %s\n", err, runtime.last_error);
        }
        NX_CHECK_INT(err, NX_OK);
    }
    NX_CHECK(marker(root, "pre"));
    NX_CHECK(marker(root, "post"));
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    NX_CHECK(marker(root, "stoppre"));
    NX_CHECK(marker(root, "stoppost"));
    nx_runtime_close(&runtime);
}

static void nx_test_socket_exec_start_failure(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "sockexec-fail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_REQUIRE(write_units(root, true, 0));
    NX_CHECK_INT(start_runtime(&runtime, root, state, control), NX_ERR_IO);
    NX_CHECK(!marker(root, "post"));
    nx_runtime_close(&runtime);
}

static uint64_t elapsed_ms(const struct timespec *start)
{
    struct timespec end;

    (void)clock_gettime(CLOCK_MONOTONIC, &end);
    return (uint64_t)((int64_t)(end.tv_sec - start->tv_sec) * 1000 +
                      (int64_t)(end.tv_nsec - start->tv_nsec) / 1000000);
}

static void nx_test_socket_exec_timeout(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    struct timespec start;
    uint64_t elapsed;

    if (!nx_tmp_make(root, sizeof(root), "sockexec-timeout")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_REQUIRE(nx_tmp_write(root, "app.service",
                            "[Service]\nType=simple\nExecStart=/bin/true\n"));
    nx_runtime_init(&runtime);
    {
        char path[384];
        FILE *fp;

        (void)snprintf(path, sizeof(path), "%s/app.socket", root);
        fp = fopen(path, "w");
        NX_REQUIRE(fp != NULL);
        (void)fprintf(fp,
                      "[Socket]\nListenStream=%s/app.sock\nService=app\n"
                      "ExecStartPre=/bin/sleep 2\nTimeoutStartSec=1\n", root);
        (void)fclose(fp);
    }
    (void)clock_gettime(CLOCK_MONOTONIC, &start);
    NX_CHECK_INT(start_runtime(&runtime, root, state, control), NX_ERR_IO);
    elapsed = elapsed_ms(&start);
    NX_CHECK(elapsed >= 800 && elapsed < 2500);
    nx_runtime_close(&runtime);
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "--write-argv0") == 0) {
        return helper_write_argv0(argv[2], argv[0]) ? 0 : 1;
    }
    NX_TEST_BEGIN();
    NX_RUN(nx_test_socket_exec_order);
    NX_RUN(nx_test_socket_exec_prefixes);
    NX_RUN(nx_test_socket_exec_start_failure);
    NX_RUN(nx_test_socket_exec_timeout);
    NX_TEST_END();
}
