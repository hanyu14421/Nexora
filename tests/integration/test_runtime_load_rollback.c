#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

static int write_service(const char *root)
{
    return nx_tmp_write(root, "app.service",
                        "[Service]\nType=simple\nExecStart=/bin/sleep 30\n");
}

static int write_socket(const char *root)
{
    char body[512];

    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s/app.sock\nService=app\n", root);
    return nx_tmp_write(root, "app.socket", body);
}

static int write_good(const char *root)
{
    return write_service(root) && write_socket(root);
}

/* After a rejected nx_runtime_load(), close must leave no loaded units,
 * listeners, timers or IPC state behind, and the same object must be able to
 * load a valid directory again. */
static void check_failed_load_cleanup(const char *tag, const char *bad_root,
                                      const char *bad_log)
{
    char good[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    nx_error err;

    if (!nx_tmp_make(good, sizeof(good), tag)) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", good);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);

    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, bad_root, state, bad_log, control);
    NX_CHECK(err != NX_OK);
    NX_CHECK(runtime.loaded == false);
    NX_CHECK(runtime.started == false);
    NX_CHECK(runtime.stopping == false);
    nx_runtime_close(&runtime);

    NX_CHECK(runtime.loaded == false);
    NX_CHECK(runtime.started == false);
    NX_CHECK(runtime.activation.prepared == false);
    NX_CHECK_INT(runtime.activation.socket_count, 0);
    NX_CHECK(runtime.timers.started == false);
    NX_CHECK(runtime.ipc.started == false);

    /* The same runtime object must accept a clean lifetime after rollback. */
    NX_CHECK(write_good(good));
    err = nx_runtime_load(&runtime, good, state, "none", control);
    NX_CHECK_INT(err, NX_OK);
    NX_CHECK(runtime.loaded == true);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK(runtime.started == true);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
    NX_CHECK(runtime.loaded == false);
}

static void nx_test_load_manager_parse_failure_rolls_back(void)
{
    char bad[256];

    if (!nx_tmp_make(bad, sizeof(bad), "rt-load-bad-service")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(nx_tmp_write(bad, "bad.service", "[Service]\nType=not-a-type\n"));
    check_failed_load_cleanup("rt-load-after-manager", bad, "none");
}

static void nx_test_load_activation_parse_failure_rolls_back(void)
{
    char bad[256];

    if (!nx_tmp_make(bad, sizeof(bad), "rt-load-bad-socket")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(write_service(bad));
    NX_CHECK(nx_tmp_write(bad, "bad.socket", "[Socket]\nListenStream=\n"));
    check_failed_load_cleanup("rt-load-after-activation", bad, "none");
}

static void nx_test_load_timer_parse_failure_rolls_back(void)
{
    char bad[256];

    if (!nx_tmp_make(bad, sizeof(bad), "rt-load-bad-timer")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(write_good(bad));
    NX_CHECK(nx_tmp_write(bad, "bad.timer", "[Timer]\nUnit=app.service\n"));
    check_failed_load_cleanup("rt-load-after-timer", bad, "none");
}

static void nx_test_load_link_failure_rolls_back(void)
{
    char bad[256];

    if (!nx_tmp_make(bad, sizeof(bad), "rt-load-bad-link")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(write_service(bad));
    NX_CHECK(nx_tmp_write(bad, "bad.socket",
                          "[Socket]\nListenStream=/tmp/nx-load-link.sock\n"
                          "Service=missing\n"));
    check_failed_load_cleanup("rt-load-after-link", bad, "none");
}

static void nx_test_load_log_failure_rolls_back(void)
{
    char bad[256];
    char log_dir[320];

    if (!nx_tmp_make(bad, sizeof(bad), "rt-load-bad-log")) {
        NX_CHECK(false);
        return;
    }
    NX_CHECK(write_good(bad));
    (void)snprintf(log_dir, sizeof(log_dir), "%s/logdir", bad);
    (void)mkdir(log_dir, 0700);
    check_failed_load_cleanup("rt-load-after-log", bad, log_dir);
}

static int open_fd_count(void)
{
    DIR *dir = opendir("/proc/self/fd");
    struct dirent *entry;
    int count = 0;

    if (dir == NULL) return -1;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
            count++;
        }
    }
    (void)closedir(dir);
    return count;
}

static void nx_test_repeated_load_failures_do_not_leak_fds(void)
{
    char bad[256];
    char state[320];
    char control[384];
    nx_runtime runtime;
    int before;
    int after;

    if (!nx_tmp_make(bad, sizeof(bad), "rt-load-repeat-fail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", bad);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    NX_CHECK(write_service(bad));
    NX_CHECK(nx_tmp_write(bad, "bad.socket", "[Socket]\nListenStream=\n"));

    for (int i = 0; i < 3; i++) {
        nx_runtime_init(&runtime);
        NX_CHECK(nx_runtime_load(&runtime, bad, state, "none", control) != NX_OK);
        nx_runtime_close(&runtime);
    }
    before = open_fd_count();
    for (int i = 0; i < 50; i++) {
        nx_runtime_init(&runtime);
        NX_CHECK(nx_runtime_load(&runtime, bad, state, "none", control) != NX_OK);
        nx_runtime_close(&runtime);
    }
    after = open_fd_count();
    NX_CHECK(before >= 0 && after == before);
}

static void nx_test_loaded_runtime_rejects_second_load(void)
{
    char root[256];
    char state[320];
    char control[384];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "rt-load-twice")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    (void)snprintf(control, sizeof(control), "%s/control.sock", state);
    nx_runtime_init(&runtime);
    NX_CHECK(write_good(root));
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", control), NX_OK);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", control),
                 NX_ERR_CONFLICT);
    NX_CHECK(runtime.loaded == true);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_load_manager_parse_failure_rolls_back);
    NX_RUN(nx_test_load_activation_parse_failure_rolls_back);
    NX_RUN(nx_test_load_timer_parse_failure_rolls_back);
    NX_RUN(nx_test_load_link_failure_rolls_back);
    NX_RUN(nx_test_load_log_failure_rolls_back);
    NX_RUN(nx_test_repeated_load_failures_do_not_leak_fds);
    NX_RUN(nx_test_loaded_runtime_rejects_second_load);
    NX_TEST_END();
}
