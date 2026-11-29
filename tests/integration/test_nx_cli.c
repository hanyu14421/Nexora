/* Behaviour test for the unified nx entry point: exit codes, help text,
 * verify routing and delegation to a module front end. */
#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef NX_CLI
#define NX_CLI "nx"
#endif
#ifndef NX_POWEROFF
#define NX_POWEROFF "poweroff"
#endif
#ifndef NX_REBOOT
#define NX_REBOOT "reboot"
#endif
#ifndef NX_HALT
#define NX_HALT "halt"
#endif
#ifndef NX_SHUTDOWN
#define NX_SHUTDOWN "shutdown"
#endif

static int run_quiet(const char *command)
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

static void fixtures(const char *tail, char *out, size_t cap)
{
    const char *root = getenv("NX_FIXTURES");

    if (root == NULL) {
        root = "tests/fixtures";
    }
    (void)snprintf(out, cap, "%s/%s", root, tail);
}

static void nx_test_help_is_discoverable(void)
{
    char path[128];
    char command[512];
    FILE *f;
    bool saw_verify = false;
    bool saw_service = false;
    bool saw_ctl = false;
    bool saw_logs = false;
    bool saw_exit_codes = false;

    (void)snprintf(path, sizeof(path), "/tmp/nx-cli-help-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command), "%s help > %s 2>&1", NX_CLI, path);
    NX_CHECK_INT(run_quiet(command), 0);
    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        char line[256];
        while (fgets(line, sizeof(line), f) != NULL) {
            if (strstr(line, "verify") != NULL) {
                saw_verify = true;
            }
            if (strstr(line, "service") != NULL) {
                saw_service = true;
            }
            if (strstr(line, "ctl") != NULL) {
                saw_ctl = true;
            }
            if (strstr(line, "logs") != NULL) {
                saw_logs = true;
            }
            if (strstr(line, "exit codes") != NULL) {
                saw_exit_codes = true;
            }
        }
        (void)fclose(f);
    }
    NX_CHECK(saw_verify);
    NX_CHECK(saw_service);
    NX_CHECK(saw_ctl);
    NX_CHECK(saw_logs);
    NX_CHECK(saw_exit_codes);
    (void)remove(path);

    /* `nx` without a command is a usage error, not a silent success. */
    (void)snprintf(command, sizeof(command), "%s > /dev/null 2>&1", NX_CLI);
    NX_CHECK_INT(run_quiet(command), 2);
    (void)snprintf(command, sizeof(command), "%s definitely-not-a-command > /dev/null 2>&1",
                   NX_CLI);
    NX_CHECK_INT(run_quiet(command), 2);

    (void)snprintf(command, sizeof(command), "%s ctl --help > /dev/null 2>&1", NX_CLI);
    NX_CHECK_INT(run_quiet(command), 0);
    (void)snprintf(command, sizeof(command), "%s ctl start > /dev/null 2>&1", NX_CLI);
    NX_CHECK_INT(run_quiet(command), 2);
    (void)snprintf(command, sizeof(command), "%s logs --help > /dev/null 2>&1", NX_CLI);
    NX_CHECK_INT(run_quiet(command), 0);
}

static void nx_test_verify_exit_codes(void)
{
    char dir[512];
    char command[768];

    fixtures("verify/ok", dir, sizeof(dir));
    (void)snprintf(command, sizeof(command), "%s verify %s > /dev/null 2>&1", NX_CLI, dir);
    NX_CHECK_INT(run_quiet(command), 0);

    fixtures("verify/bad", dir, sizeof(dir));
    (void)snprintf(command, sizeof(command), "%s verify %s > /dev/null 2>&1", NX_CLI, dir);
    NX_CHECK_INT(run_quiet(command), 1);

    /* Usage errors keep their own exit code so scripts can tell them apart. */
    (void)snprintf(command, sizeof(command), "%s verify > /dev/null 2>&1", NX_CLI);
    NX_CHECK_INT(run_quiet(command), 2);
    (void)snprintf(command, sizeof(command), "%s verify --bogus /tmp > /dev/null 2>&1", NX_CLI);
    NX_CHECK_INT(run_quiet(command), 2);
}

static void nx_test_verify_fix_normalizes(void)
{
    char path[128];
    char command[768];
    FILE *f;
    char text[256];

    (void)snprintf(path, sizeof(path), "/tmp/nx-cli-fix-%ld.service", (long)getpid());
    f = fopen(path, "w");
    NX_CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    NX_CHECK(fputs("[service]\nexecstart : /bin/true\n", f) != EOF);
    NX_CHECK(fclose(f) == 0);
    (void)snprintf(command, sizeof(command), "%s verify --fix %s > /dev/null 2>&1", NX_CLI, path);
    NX_CHECK_INT(run_quiet(command), 0);
    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        size_t n = fread(text, 1, sizeof(text) - 1u, f);
        fclose(f);
        text[n] = '\0';
        NX_CHECK(strstr(text, "[Service]\nExecStart=/bin/true\n") == text);
    }
    (void)remove(path);

    (void)snprintf(command, sizeof(command), "%s verify --fix --json %s > /dev/null 2>&1", NX_CLI,
                   path);
    NX_CHECK_INT(run_quiet(command), 2);
}

static void nx_test_verify_is_read_only(void)
{
    char dir[512];
    char command[768];
    char probe[640];
    FILE *f;

    fixtures("verify/ok", dir, sizeof(dir));
    (void)snprintf(probe, sizeof(probe), "%s/web.socket", dir);
    f = fopen(probe, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        (void)fclose(f);
    }
    (void)snprintf(command, sizeof(command),
                   "%s verify %s --json > /dev/null 2>&1", NX_CLI, dir);
    NX_CHECK_INT(run_quiet(command), 0);
    /* Nothing was created next to the units: the checker owns no runtime state. */
    (void)snprintf(probe, sizeof(probe), "%s/..verify-state", dir);
    NX_CHECK_INT(access(probe, F_OK), -1);
}

static void nx_test_delegation_keeps_exit_code(void)
{
    char command[512];

    (void)snprintf(command, sizeof(command), "%s env > /dev/null 2>&1", NX_CLI);
    NX_CHECK_INT(run_quiet(command), 0);
    /* The delegated program owns its argument errors. */
    (void)snprintf(command, sizeof(command), "%s service > /dev/null 2>&1", NX_CLI);
    NX_CHECK_INT(run_quiet(command), 2);
}

static void nx_test_all_scans_system_dirs(void)
{
    char dir[512];
    char missing[128];
    char command[1024];
    char log[128];
    FILE *f;
    bool saw_note = false;

    /* --all is driven by NX_VERIFY_ALL_DIRS so the test does not depend on
     * the host's real unit directories. */
    fixtures("verify/ok", dir, sizeof(dir));
    (void)snprintf(command, sizeof(command),
                   "NX_VERIFY_ALL_DIRS=%s %s verify --all > /dev/null 2>&1", dir, NX_CLI);
    NX_CHECK_INT(run_quiet(command), 0);

    fixtures("verify/bad", dir, sizeof(dir));
    (void)snprintf(command, sizeof(command),
                   "NX_VERIFY_ALL_DIRS=%s %s verify --all > /dev/null 2>&1", dir, NX_CLI);
    NX_CHECK_INT(run_quiet(command), 1);

    /* An absent directory is skipped with a note; it is not a configuration
     * error by itself. */
    fixtures("verify/ok", dir, sizeof(dir));
    (void)snprintf(missing, sizeof(missing), "/tmp/nx-cli-absent-%ld", (long)getpid());
    (void)snprintf(log, sizeof(log), "/tmp/nx-cli-all-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command),
                   "NX_VERIFY_ALL_DIRS=%s:%s %s verify --all > %s 2>&1", dir, missing, NX_CLI,
                   log);
    NX_CHECK_INT(run_quiet(command), 0);
    f = fopen(log, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        char line[256];
        while (fgets(line, sizeof(line), f) != NULL) {
            if (strstr(line, "absent and skipped") != NULL) {
                saw_note = true;
            }
        }
        (void)fclose(f);
    }
    NX_CHECK(saw_note);
    (void)remove(log);

    /* A list that resolves to nothing is an error, never a silent pass. */
    (void)snprintf(command, sizeof(command),
                   "NX_VERIFY_ALL_DIRS=%s %s verify --all > /dev/null 2>&1", missing, NX_CLI);
    NX_CHECK_INT(run_quiet(command), 1);
}

static void nx_test_shutdown_alias_help(void)
{
    char command[768];
    char path[128];
    FILE *f;
    bool saw_action = false;
    bool saw_control = false;

    (void)snprintf(path, sizeof(path), "/tmp/nx-alias-help-%ld.txt", (long)getpid());
    (void)snprintf(command, sizeof(command), "%s --help > %s 2>&1", NX_POWEROFF, path);
    NX_CHECK_INT(run_quiet(command), 0);
    f = fopen(path, "r");
    NX_CHECK(f != NULL);
    if (f != NULL) {
        char line[256];
        while (fgets(line, sizeof(line), f) != NULL) {
            if (strstr(line, "shutdown request") != NULL) {
                saw_action = true;
            }
            if (strstr(line, "/run/nexora/control.sock") != NULL) {
                saw_control = true;
            }
        }
        (void)fclose(f);
    }
    NX_CHECK(saw_action);
    NX_CHECK(saw_control);
    (void)remove(path);

    (void)snprintf(command, sizeof(command), "%s --bogus > /dev/null 2>&1", NX_REBOOT);
    NX_CHECK_INT(run_quiet(command), 2);
    (void)snprintf(command, sizeof(command), "%s --bogus > /dev/null 2>&1", NX_HALT);
    NX_CHECK_INT(run_quiet(command), 2);
    (void)snprintf(command, sizeof(command), "%s --help > /dev/null 2>&1", NX_SHUTDOWN);
    NX_CHECK_INT(run_quiet(command), 0);
    (void)snprintf(command, sizeof(command), "%s -h --control=/nonexistent > /dev/null 2>&1",
                   NX_SHUTDOWN);
    NX_CHECK_INT(run_quiet(command), 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_help_is_discoverable);
    NX_RUN(nx_test_shutdown_alias_help);
    NX_RUN(nx_test_verify_exit_codes);
    NX_RUN(nx_test_verify_is_read_only);
    NX_RUN(nx_test_verify_fix_normalizes);
    NX_RUN(nx_test_delegation_keeps_exit_code);
    NX_RUN(nx_test_all_scans_system_dirs);
    NX_TEST_END();
}
