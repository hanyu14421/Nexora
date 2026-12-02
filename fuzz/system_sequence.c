#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/service/manager.h"
#include "nexora/service/state.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NX_SYSTEM_FUZZ_MAX_INPUT 4096u
#define NX_SYSTEM_FUZZ_MAX_OPS 64u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void fail(void)
{
    __builtin_trap();
}

static void cleanup_fixture(const char *root);

static bool write_unit(const char *root, const char *name, const char *body)
{
    char path[320];
    int fd;
    size_t len = strlen(body);
    ssize_t written;

    if (snprintf(path, sizeof(path), "%s/%s", root, name) >= (int)sizeof(path)) {
        return false;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        return false;
    }
    written = write(fd, body, len);
    (void)close(fd);
    if (written != (ssize_t)len) {
        (void)unlink(path);
        return false;
    }
    return true;
}

static bool make_fixture(char root[256])
{
    char templ[] = "/tmp/nx-system-fuzz-XXXXXX";
    char *dir;
    static const char service[] =
        "[Service]\n"
        "Type=simple\n"
        "ExecStart=/bin/sleep 30\n"
        "TimeoutStopSec=1\n"
        "Restart=no\n";

    dir = mkdtemp(templ);
    if (dir == NULL) {
        return false;
    }
    if (strlen(dir) >= 256u) {
        (void)rmdir(dir);
        return false;
    }
    strcpy(root, dir);
    if (!write_unit(root, "a.service", service)) {
        (void)rmdir(root);
        return false;
    }
    if (!write_unit(root, "b.service",
                    "[Unit]\nRequires=a.service\nAfter=a.service\n"
                    "[Service]\nType=simple\n"
                    "ExecStart=/bin/sleep 30\n"
                    "TimeoutStopSec=1\nRestart=no\n")) {
        cleanup_fixture(root);
        return false;
    }
    return true;
}

static void cleanup_fixture(const char *root)
{
    char path[320];

    if (snprintf(path, sizeof(path), "%s/a.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    if (snprintf(path, sizeof(path), "%s/b.service", root) < (int)sizeof(path)) {
        (void)unlink(path);
    }
    (void)rmdir(root);
}

static void check_query_is_pure(nx_manager *mgr)
{
    nx_service_state before_a = nx_manager_state(mgr, "a");
    nx_service_state before_b = nx_manager_state(mgr, "b");
    nx_service_state after_a = nx_manager_state(mgr, "a");
    nx_service_state after_b = nx_manager_state(mgr, "b");

    if (before_a != after_a || before_b != after_b) {
        fail();
    }
}

static void check_requires(nx_manager *mgr)
{
    nx_service_state a = nx_manager_state(mgr, "a");
    nx_service_state b = nx_manager_state(mgr, "b");

    if (b == NX_SERVICE_RUNNING && a != NX_SERVICE_RUNNING) {
        fail();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char root[256];
    nx_manager mgr;
    nx_unit_diag diag;
    size_t i;
    size_t ops;

    if (data == NULL || size > NX_SYSTEM_FUZZ_MAX_INPUT) {
        return 0;
    }
    if (!make_fixture(root)) {
        return 0;
    }

    nx_manager_init(&mgr);
    if (nx_manager_load_dir(&mgr, root, &diag) != NX_OK) {
        cleanup_fixture(root);
        return 0;
    }

    ops = size < NX_SYSTEM_FUZZ_MAX_OPS ? size : NX_SYSTEM_FUZZ_MAX_OPS;
    for (i = 0; i < ops; i++) {
        unsigned op = data[i] % 7u;

        switch (op) {
        case 0:
            if (nx_manager_start(&mgr, "a") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_RUNNING) {
                    fail();
                }
            }
            break;
        case 1:
            if (nx_manager_stop(&mgr, "a") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_STOPPED ||
                    nx_manager_state(&mgr, "b") != NX_SERVICE_STOPPED) {
                    fail();
                }
            }
            break;
        case 2:
            if (nx_manager_start(&mgr, "b") == NX_OK) {
                if (nx_manager_state(&mgr, "a") != NX_SERVICE_RUNNING ||
                    nx_manager_state(&mgr, "b") != NX_SERVICE_RUNNING) {
                    fail();
                }
            }
            break;
        case 3:
            if (nx_manager_stop(&mgr, "b") == NX_OK) {
                if (nx_manager_state(&mgr, "b") != NX_SERVICE_STOPPED) {
                    fail();
                }
            }
            break;
        case 4:
            (void)nx_manager_poll(&mgr, 0);
            break;
        case 5:
            check_query_is_pure(&mgr);
            break;
        case 6:
            check_requires(&mgr);
            break;
        default:
            break;
        }
    }

    if (nx_manager_shutdown(&mgr) != NX_OK) {
        fail();
    }
    if (nx_manager_state(&mgr, "a") != NX_SERVICE_STOPPED ||
        nx_manager_state(&mgr, "b") != NX_SERVICE_STOPPED) {
        fail();
    }
    cleanup_fixture(root);
    return 0;
}
