#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/process.h"

static void sleep_ms(unsigned ms)
{
    struct timespec ts = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L};

    (void)nanosleep(&ts, NULL);
}

static int wait_child(nx_proc *proc)
{
    unsigned i;

    for (i = 0; i < 600 && proc->active; i++) {
        (void)nx_proc_poll(proc);
        sleep_ms(5);
    }
    if (proc->active) {
        (void)nx_proc_signal(proc, SIGKILL);
        return 0;
    }
    nx_proc_reap(proc);
    return proc->containment == NULL && !proc->signaled && proc->code == 0;
}

static int file_text(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "r");
    size_t used;

    if (f == NULL) {
        return 0;
    }
    used = fread(out, 1, cap - 1, f);
    out[used] = '\0';
    (void)fclose(f);
    return 1;
}

static ssize_t self_path(char *out, size_t cap)
{
    return readlink("/proc/self/exe", out, cap - 1);
}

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

static void test_custom_argv0(void)
{
    char root[256];
    char marker[320];
    char exe[512];
    char command[1400];
    char text[128];
    ssize_t n;
    nx_proc proc;

    if (!nx_tmp_make(root, sizeof(root), "exec-prefix-argv0")) {
        NX_CHECK(false);
        return;
    }
    n = self_path(exe, sizeof(exe));
    NX_REQUIRE(n > 0);
    exe[n] = '\0';
    (void)snprintf(marker, sizeof(marker), "%s/argv0", root);
    (void)snprintf(command, sizeof(command), "@%s custom0 --write-argv0 %s", exe, marker);
    NX_REQUIRE_INT(nx_proc_spawn(command, &proc, 1000), NX_OK);
    NX_CHECK(wait_child(&proc));
    NX_REQUIRE(file_text(marker, text, sizeof(text)));
    NX_CHECK_STR(text, "custom0");
}

static void test_colon_disables_expansion(void)
{
    char root[256];
    char marker[320];
    char command[768];
    char text[128];
    nx_proc proc;

    if (!nx_tmp_make(root, sizeof(root), "exec-prefix-colon")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(marker, sizeof(marker), "%s/colon", root);
    NX_REQUIRE(setenv("NXPREFIX_VALUE", "expanded", 1) == 0);
    (void)snprintf(command, sizeof(command),
                   ":printf '%%s\\n' \"$NXPREFIX_VALUE\" > %s", marker);
    NX_REQUIRE_INT(nx_proc_spawn(command, &proc, 1000), NX_OK);
    NX_CHECK(wait_child(&proc));
    NX_REQUIRE(file_text(marker, text, sizeof(text)));
    NX_CHECK_STR(text, "$NXPREFIX_VALUE\n");
    (void)unsetenv("NXPREFIX_VALUE");
}

static void test_privilege_prefixes_and_invalid_argv(void)
{
    nx_proc proc;

    NX_REQUIRE_INT(nx_proc_spawn("+/bin/true", &proc, 1000), NX_OK);
    NX_CHECK(wait_child(&proc));
    NX_REQUIRE_INT(nx_proc_spawn("!!/bin/true", &proc, 1000), NX_OK);
    NX_CHECK(wait_child(&proc));
    NX_CHECK_INT(nx_proc_spawn("@relative arg0", &proc, 1000), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK_INT(nx_proc_spawn("@/bin/echo", &proc, 1000), NX_ERR_INVALID_ARGUMENT);
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "--write-argv0") == 0) {
        return helper_write_argv0(argv[2], argv[0]) ? 0 : 1;
    }
    (void)nx_tmp_write; /* tempdir.h keeps both helpers for all test users. */
    NX_TEST_BEGIN();
    NX_RUN(test_custom_argv0);
    NX_RUN(test_colon_disables_expansion);
    NX_RUN(test_privilege_prefixes_and_invalid_argv);
    NX_TEST_END();
}
