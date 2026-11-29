#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <unistd.h>

#include "nexora/pid1/bootstrap.h"
#include "nexora/pid1/console.h"
#include "nexora/pid1/mount.h"

static void nx_test_early_mount_plan(void)
{
    size_t count = 0;
    const nx_pid1_mount_spec *plan = nx_pid1_early_mounts(&count);

    NX_CHECK(plan != NULL);
    NX_CHECK_INT(count, 4);
    NX_CHECK_STR(plan[0].target, "/proc");
    NX_CHECK_STR(plan[0].fstype, "proc");
    NX_CHECK(plan[0].required);
    NX_CHECK_STR(plan[1].target, "/sys");
    NX_CHECK_STR(plan[1].fstype, "sysfs");
    NX_CHECK(plan[1].required);
    NX_CHECK_STR(plan[2].target, "/dev");
    NX_CHECK_STR(plan[2].fstype, "devtmpfs");
    NX_CHECK(plan[2].required);
    NX_CHECK_STR(plan[3].target, "/run");
    NX_CHECK_STR(plan[3].fstype, "tmpfs");
    NX_CHECK(!plan[3].required);
}

static void nx_test_console_file(void)
{
    char root[256];
    char path[320];
    char buf[128];
    nx_pid1_console console = {-1, false};
    FILE *f;

    if (!nx_tmp_make(root, sizeof(root), "pid1-console")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(path, sizeof(path), "%s/console.log", root);
    NX_CHECK(nx_tmp_write(root, "console.log", ""));
    NX_CHECK_INT(nx_pid1_console_open(&console, path), NX_OK);
    NX_CHECK(console.fd >= 0);
    nx_pid1_console_write(&console, "boot line %d\n", 42);
    nx_pid1_console_close(&console);
    NX_CHECK_INT(console.fd, -1);

    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        NX_CHECK(fgets(buf, sizeof(buf), f) != NULL);
        NX_CHECK(strstr(buf, "boot line 42") != NULL);
        (void)fclose(f);
    }
}

static void nx_test_bootstrap_requires_pid1(void)
{
    nx_pid1_bootstrap_config config;
    nx_pid1_stage stage = NX_PID1_STAGE_NONE;

    memset(&config, 0, sizeof(config));
    if (getpid() == 1) {
        return; /* cannot exercise the non-PID-1 refusal inside PID 1 tests */
    }
    NX_CHECK_INT(nx_pid1_bootstrap(&config, &stage), NX_ERR_UNSUPPORTED);
    NX_CHECK_INT(stage, NX_PID1_STAGE_NONE);
}

static void nx_test_transitions(void)
{
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_NONE, NX_PID1_STAGE_EARLY), NX_OK);
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_EARLY, NX_PID1_STAGE_SERVICES), NX_OK);
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_SERVICES, NX_PID1_STAGE_RUNNING), NX_OK);
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_RUNNING, NX_PID1_STAGE_SHUTDOWN), NX_OK);
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_SERVICES, NX_PID1_STAGE_SHUTDOWN), NX_OK);
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_SERVICES, NX_PID1_STAGE_SERVICES), NX_OK);
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_NONE, NX_PID1_STAGE_RUNNING),
                 NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_SERVICES, NX_PID1_STAGE_EARLY),
                 NX_ERR_CONFLICT);
    NX_CHECK_INT(nx_pid1_transition(NX_PID1_STAGE_NONE, NX_PID1_STAGE_NONE),
                 NX_ERR_CONFLICT);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_early_mount_plan);
    NX_RUN(nx_test_console_file);
    NX_RUN(nx_test_bootstrap_requires_pid1);
    NX_RUN(nx_test_transitions);
    NX_TEST_END();
}
