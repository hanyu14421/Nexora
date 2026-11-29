/* Behaviour test for the dedicated PID 1 entry point. */
#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef NX_INIT
#define NX_INIT "nx-init"
#endif

static int run_status(const char *command)
{
    int status = system(command);

    if (status == -1) {
        return -1;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -2;
}

static void nx_test_help_does_not_require_pid1(void)
{
    char path[128];
    char command[512];
    FILE *f;
    bool saw_usage = false;

    (void)snprintf(path, sizeof(path), "/tmp/nx-init-help-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command), "%s -h > %s 2>&1", NX_INIT, path);
    NX_CHECK_INT(run_status(command), 0);
    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        char line[256];
        while (fgets(line, sizeof(line), f) != NULL) {
            if (strstr(line, "usage:") != NULL) {
                saw_usage = true;
            }
        }
        (void)fclose(f);
    }
    NX_CHECK(saw_usage);
    (void)unlink(path);
}

static void nx_test_refuses_non_pid1(void)
{
    char path[128];
    char command[512];
    FILE *f;
    bool saw_refusal = false;

    (void)snprintf(path, sizeof(path), "/tmp/nx-init-refuse-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command), "%s --unit-dir=/tmp > %s 2>&1", NX_INIT, path);
    NX_CHECK_INT(run_status(command), 2);
    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        char line[256];
        while (fgets(line, sizeof(line), f) != NULL) {
            if (strstr(line, "requires pid 1") != NULL) {
                saw_refusal = true;
            }
        }
        (void)fclose(f);
    }
    NX_CHECK(saw_refusal);
    (void)unlink(path);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_help_does_not_require_pid1);
    NX_RUN(nx_test_refuses_non_pid1);
    NX_TEST_END();
}
