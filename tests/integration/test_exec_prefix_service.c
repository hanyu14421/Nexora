#define _POSIX_C_SOURCE 200809L

#include "harness.h"
#include "tempdir.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nexora/service/manager.h"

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

static int wait_file(const char *path)
{
    unsigned i;

    for (i = 0; i < 200; i++) {
        if (access(path, F_OK) == 0) {
            return 1;
        }
        {
            struct timespec ts = {0, 5 * 1000 * 1000};

            (void)nanosleep(&ts, NULL);
        }
    }
    return 0;
}

static void test_service_exec_prefixes(void)
{
    char root[256];
    char start_marker[320];
    char stop_marker[320];
    char body[1024];
    char text[128];
    nx_manager mgr;
    nx_unit_diag diag;
    bool loaded;

    if (!nx_tmp_make(root, sizeof(root), "exec-prefix-service")) {
        NX_CHECK(false);
        return;
    }
    (void)snprintf(start_marker, sizeof(start_marker), "%s/argv0", root);
    (void)snprintf(stop_marker, sizeof(stop_marker), "%s/stop", root);
    (void)snprintf(body, sizeof(body),
                   "[Service]\nType=simple\n"
                   "ExecStart=@/bin/sh custom0 -c 'printf %%s \"$0\" > %s; sleep 30'\n"
                   "ExecStop=:printf '%%s\\n' \"$HOME\" > %s\n"
                   "TimeoutStopSec=2\n",
                   start_marker, stop_marker);
    nx_manager_init(&mgr);
    NX_REQUIRE(nx_tmp_write(root, "prefix.service", body));
    loaded = nx_manager_load_dir(&mgr, root, &diag) == NX_OK;
    NX_REQUIRE(loaded);
    NX_REQUIRE_INT(nx_manager_start(&mgr, "prefix"), NX_OK);
    NX_REQUIRE(wait_file(start_marker));
    NX_REQUIRE(file_text(start_marker, text, sizeof(text)));
    NX_CHECK_STR(text, "custom0");

    NX_REQUIRE_INT(nx_manager_stop(&mgr, "prefix"), NX_OK);
    NX_REQUIRE(file_text(stop_marker, text, sizeof(text)));
    NX_CHECK_STR(text, "$HOME\n");
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_service_exec_prefixes);
    NX_TEST_END();
}
