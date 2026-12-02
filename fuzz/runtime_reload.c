#define _POSIX_C_SOURCE 200809L
#include "nexora/runtime/runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Controlled runtime socket reload: input selects a fixed transition only.
 * Endpoint paths, service names and socket options stay inside a private
 * temporary directory, so the target never binds an address chosen by the
 * fuzzer or executes a unit-controlled command. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int write_text(const char *dir, const char *name, const char *text)
{
    char path[512];
    int fd;
    size_t len = strlen(text);

    (void)snprintf(path, sizeof(path), "%s/%s", dir, name);
    fd = open(path, 1 | 0100 | 0200, 0600);
    if (fd < 0) return -1;
    while (len > 0u) {
        ssize_t n = write(fd, text, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            (void)close(fd);
            return -1;
        }
        text += (size_t)n;
        len -= (size_t)n;
    }
    return close(fd);
}

static int write_socket(const char *dir, const char *text)
{
    return write_text(dir, "app.socket", text);
}

static void remove_file(const char *dir, const char *name)
{
    char path[512];
    (void)snprintf(path, sizeof(path), "%s/%s", dir, name);
    (void)unlink(path);
}

static void remove_tree(const char *dir)
{
    char state[512];
    remove_file(dir, "app.service");
    remove_file(dir, "app.socket");
    remove_file(dir, "control.sock");
    remove_file(dir, "s0.sock");
    remove_file(dir, "s1.sock");
    remove_file(dir, "s2.sock");
    {
        char s2[512];
        (void)snprintf(s2, sizeof(s2), "%s/s2.sock", dir);
        (void)rmdir(s2);
    }
    (void)snprintf(state, sizeof(state), "%s/state", dir);
    (void)rmdir(state);
    (void)rmdir(dir);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char dir[] = "/tmp/nexora-runtime-reload-fuzz-XXXXXX";
    char state[sizeof(dir) + 8];
    char control[sizeof(dir) + 16];
    char s0[sizeof(dir) + 16];
    char s1[sizeof(dir) + 16];
    char s2[sizeof(dir) + 16];
    char body[768];
    nx_runtime runtime;
    nx_error err;
    unsigned mode;
    bool expect_ok;
    bool remove_unit = false;
    size_t expect_sockets;

    if (size == 0u || mkdtemp(dir) == NULL) return 0;
    (void)snprintf(state, sizeof(state), "%s/state", dir);
    (void)snprintf(control, sizeof(control), "%s/control.sock", dir);
    (void)snprintf(s0, sizeof(s0), "%s/s0.sock", dir);
    (void)snprintf(s1, sizeof(s1), "%s/s1.sock", dir);
    (void)snprintf(s2, sizeof(s2), "%s/s2.sock", dir);
    (void)mkdir(state, 0700);

    if (write_text(dir, "app.service",
                   "[Service]\nType=simple\nExecStart=/bin/true\n") != 0) {
        remove_tree(dir);
        return 0;
    }
    (void)snprintf(body, sizeof(body),
                   "[Socket]\nListenStream=%s\nService=app\n", s0);
    if (write_socket(dir, body) != 0) {
        remove_tree(dir);
        return 0;
    }

    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, dir, state, "none", control);
    if (err != NX_OK || nx_runtime_start(&runtime) != NX_OK) {
        nx_runtime_close(&runtime);
        remove_tree(dir);
        return 0;
    }

    mode = data[0] % 6u;
    expect_ok = true;
    expect_sockets = 1;
    switch (mode) {
    case 0: /* unchanged */
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s\nService=app\n", s0);
        break;
    case 1: /* add one endpoint; the old endpoint stays retained */
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s\nListenStream=%s\nService=app\n",
                       s0, s1);
        expect_sockets = 2;
        break;
    case 2: /* remove the socket unit; no unit means no listener */
        remove_unit = true;
        expect_sockets = 0;
        break;
    case 3: /* malformed reload; the live endpoint must survive */
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=\n");
        expect_ok = false;
        break;
    case 4: /* service link structural change is rejected by reload */
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s\nService=missing\n", s0);
        expect_ok = false;
        break;
    default: /* one of several new listeners fails to bind */
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s\nListenStream=%s\n"
                       "ListenStream=%s\nService=app\n", s0, s1, s2);
        expect_ok = false;
        break;
    }

    if (mode == 5u) {
        (void)mkdir(s2, 0700);
    }
    if (remove_unit) {
        remove_file(dir, "app.socket");
    } else if (write_socket(dir, body) != 0) {
        nx_runtime_close(&runtime);
        remove_tree(dir);
        return 0;
    }
    err = nx_runtime_reload_sockets(&runtime);
    if (err != NX_OK) {
        if (expect_ok) __builtin_trap();
        if (runtime.activation.socket_count != 1) __builtin_trap();
        if (access(s0, F_OK) != 0) __builtin_trap();
        if (access(s1, F_OK) == 0) __builtin_trap();
        if (nx_runtime_reload_sockets(&runtime) != NX_OK) __builtin_trap();
        if (runtime.activation.socket_count != 1) __builtin_trap();
    } else {
        if (!expect_ok) __builtin_trap();
        if (runtime.activation.socket_count != expect_sockets) __builtin_trap();
        if (expect_sockets == 0 && access(s0, F_OK) == 0) __builtin_trap();
        if (expect_sockets > 0 && access(s0, F_OK) != 0) __builtin_trap();
        if (expect_sockets > 1 && access(s1, F_OK) != 0) __builtin_trap();
    }

    if (mode == 5u) {
        (void)rmdir(s2);
    }
    if (nx_runtime_stop(&runtime) != NX_OK) __builtin_trap();
    nx_runtime_close(&runtime);
    if (runtime.loaded) __builtin_trap();
    if (access(s0, F_OK) == 0 || access(s1, F_OK) == 0) __builtin_trap();
    remove_tree(dir);
    return 0;
}
