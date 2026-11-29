#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nexora/runtime/runtime.h"

static void sleep_ms(unsigned ms)
{
    struct timespec ts;

    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static bool write_boot(const char *root, const char *text)
{
    return nx_tmp_write(root, "boot.service", text);
}

static bool write_recovery(const char *root)
{
    return nx_tmp_write(root, "recovery.service",
                        "[Lifecycle]\nKind=internal\nReady=immediate\n");
}

static bool wait_for_recovery(nx_runtime *runtime)
{
    for (unsigned i = 0; i < 3000; i++) {
        NX_CHECK_INT(nx_runtime_step(runtime, 0), NX_OK);
        if (nx_runtime_recovery_active(runtime) &&
            nx_manager_state(&runtime->manager, runtime->recovery_unit) ==
                NX_SERVICE_RUNNING) {
            return true;
        }
        sleep_ms(1);
    }
    return false;
}

static bool wait_for_shutdown(nx_runtime *runtime)
{
    for (unsigned i = 0; i < 3000; i++) {
        NX_CHECK_INT(nx_runtime_step(runtime, 0), NX_OK);
        if (runtime->shutdown_requested) {
            return true;
        }
        sleep_ms(1);
    }
    return false;
}

static void nx_test_boot_failure_enters_recovery(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-boot-fail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    NX_CHECK(write_recovery(root));
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    NX_CHECK(wait_for_recovery(&runtime));
    NX_CHECK(runtime.boot_failed);
    NX_CHECK(runtime.shutdown_requested == false);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "boot"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "recovery"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_boot_failure_without_recovery_fails_closed(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-boot-no-fallback")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    NX_CHECK(wait_for_shutdown(&runtime));
    NX_CHECK(runtime.boot_failed);
    NX_CHECK(runtime.recovery_unsupported);
    NX_CHECK(strcmp(runtime.shutdown_action, "poweroff") == 0);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_explicit_shutdown_is_not_boot_failure(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-explicit-stop")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=internal\nReady=immediate\n"));
    NX_CHECK(write_recovery(root));
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    for (unsigned i = 0; i < 100; i++) {
        NX_CHECK_INT(nx_runtime_step(&runtime, 0), NX_OK);
        if (nx_manager_state(&runtime.manager, "boot") == NX_SERVICE_RUNNING) {
            break;
        }
        sleep_ms(1);
    }
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "boot"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_runtime_request_shutdown(&runtime, "reboot"), NX_OK);
    NX_CHECK_INT(nx_runtime_step(&runtime, 0), NX_OK);
    NX_CHECK(!nx_runtime_recovery_active(&runtime));
    NX_CHECK(!runtime.recovery_attempted);
    NX_CHECK(runtime.shutdown_requested);
    NX_CHECK(strcmp(runtime.shutdown_action, "reboot") == 0);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_manual_recovery_stops_boot(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-manual")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=internal\nReady=immediate\n"));
    NX_CHECK(write_recovery(root));
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    for (unsigned i = 0; i < 100; i++) {
        NX_CHECK_INT(nx_runtime_step(&runtime, 0), NX_OK);
        if (nx_manager_state(&runtime.manager, "boot") == NX_SERVICE_RUNNING) {
            break;
        }
        sleep_ms(1);
    }
    NX_CHECK_INT(nx_runtime_request_recovery(&runtime, "operator request"), NX_OK);
    NX_CHECK(wait_for_recovery(&runtime));
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "boot"), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "recovery"), NX_SERVICE_RUNNING);
    NX_CHECK(strstr(nx_runtime_recovery_reason(&runtime), "operator") != NULL);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_group_boot_failure_enters_recovery(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-group-fail")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(nx_tmp_write(root, "bad.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    NX_CHECK(nx_tmp_write(root, "boot.service",
                          "[Lifecycle]\nKind=group\n[Unit]\nRequires=bad\n"));
    NX_CHECK(write_recovery(root));
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    NX_CHECK(wait_for_recovery(&runtime));
    NX_CHECK(runtime.boot_failed);
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "recovery"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_recovery_stopped_before_running_fails_closed(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-stopped-before-running")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    NX_CHECK(nx_tmp_write(root, "bad.service",
                          "[Lifecycle]\nKind=scripted\n[Service]\n"
                          "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    NX_CHECK(nx_tmp_write(root, "recovery.service",
                          "[Lifecycle]\nKind=group\n[Unit]\nRequires=bad\n"));
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    NX_CHECK(wait_for_shutdown(&runtime));
    NX_CHECK(runtime.recovery_attempted);
    NX_CHECK(runtime.recovery_done);
    NX_CHECK(!nx_runtime_recovery_active(&runtime));
    NX_CHECK(strcmp(runtime.shutdown_action, "poweroff") == 0);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_shutdown_wins_over_recovery(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-shutdown-wins")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    NX_CHECK(write_recovery(root));
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    NX_CHECK(wait_for_recovery(&runtime));
    NX_CHECK_INT(nx_runtime_request_shutdown(&runtime, "reboot"), NX_OK);
    NX_CHECK(!nx_runtime_recovery_active(&runtime));
    NX_CHECK(runtime.recovery_done);
    NX_CHECK(runtime.shutdown_requested);
    NX_CHECK(strcmp(runtime.shutdown_action, "reboot") == 0);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static int recovery_prompt_choice;

static int choose_recovery(void *ctx, const char *reason, bool recovery_available)
{
    (void)ctx;
    (void)reason;
    (void)recovery_available;
    return recovery_prompt_choice;
}

static void nx_test_prompt_abort_yields_to_signal(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;
    bool requested = false;

    if (!nx_tmp_make(root, sizeof(root), "recovery-prompt-abort")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    NX_CHECK(write_recovery(root));
    recovery_prompt_choice = NX_RECOVERY_PROMPT_ABORTED;
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    nx_runtime_set_recovery_prompt(&runtime, choose_recovery, NULL);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    for (unsigned i = 0; i < 3000; i++) {
        NX_CHECK_INT(nx_runtime_step(&runtime, 0), NX_OK);
        if (runtime.recovery_requested) {
            requested = true;
            break;
        }
        sleep_ms(1);
    }
    NX_CHECK(requested);
    NX_CHECK(!runtime.recovery_prompted);
    NX_CHECK(!nx_runtime_recovery_active(&runtime));
    NX_CHECK(!runtime.shutdown_requested);
    recovery_prompt_choice = 'p';
    NX_CHECK(wait_for_shutdown(&runtime));
    NX_CHECK(strcmp(runtime.shutdown_action, "poweroff") == 0);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_prompt_can_reboot(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-prompt-reboot")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    NX_CHECK(write_recovery(root));
    recovery_prompt_choice = 'r';
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    nx_runtime_set_recovery_prompt(&runtime, choose_recovery, NULL);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    NX_CHECK(wait_for_shutdown(&runtime));
    NX_CHECK(!nx_runtime_recovery_active(&runtime));
    NX_CHECK(strcmp(runtime.shutdown_action, "reboot") == 0);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

static void nx_test_prompt_can_enter_recovery(void)
{
    char root[256];
    char state[320];
    nx_runtime runtime;

    if (!nx_tmp_make(root, sizeof(root), "recovery-prompt-enter")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(state, sizeof(state), "%s/state", root);
    NX_CHECK(write_boot(root,
                        "[Lifecycle]\nKind=scripted\n[Service]\n"
                        "ExecStart=/bin/sh -c 'exit 7'\nTimeoutStartSec=2\n"));
    NX_CHECK(write_recovery(root));
    recovery_prompt_choice = 'e';
    nx_runtime_init(&runtime);
    NX_CHECK_INT(nx_runtime_load(&runtime, root, state, "none", NULL), NX_OK);
    NX_CHECK_INT(nx_runtime_start(&runtime), NX_OK);
    NX_CHECK_INT(nx_runtime_configure_boot(&runtime, "boot", "recovery"), NX_OK);
    nx_runtime_set_recovery_prompt(&runtime, choose_recovery, NULL);
    NX_CHECK_INT(nx_runtime_start_boot(&runtime), NX_OK);
    NX_CHECK(wait_for_recovery(&runtime));
    NX_CHECK_INT(nx_manager_state(&runtime.manager, "recovery"), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_runtime_stop(&runtime), NX_OK);
    nx_runtime_close(&runtime);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_boot_failure_enters_recovery);
    NX_RUN(nx_test_group_boot_failure_enters_recovery);
    NX_RUN(nx_test_boot_failure_without_recovery_fails_closed);
    NX_RUN(nx_test_explicit_shutdown_is_not_boot_failure);
    NX_RUN(nx_test_manual_recovery_stops_boot);
    NX_RUN(nx_test_prompt_can_reboot);
    NX_RUN(nx_test_prompt_can_enter_recovery);
    NX_RUN(nx_test_prompt_abort_yields_to_signal);
    NX_RUN(nx_test_recovery_stopped_before_running_fails_closed);
    NX_RUN(nx_test_shutdown_wins_over_recovery);
    NX_TEST_END();
}
