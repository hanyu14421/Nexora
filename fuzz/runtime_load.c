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

/* Build an isolated unit directory with mixed .service/.socket/.timer files,
 * then drive the full runtime load transaction. The runtime is closed without
 * starting listeners or services in this target. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define NX_RUNTIME_FUZZ_FILES 6u

static int write_segment(const char *dir, size_t index, unsigned type,
                         const uint8_t *data, size_t len)
{
    static const char *suffix[] = {"service", "socket", "timer"};
    char path[512];
    int fd;

    (void)snprintf(path, sizeof(path), "%s/u%zu.%s", dir, index,
                   suffix[type % 3u]);
    fd = open(path, 1 /* O_WRONLY */ | 0100 /* O_CREAT */ | 0200 /* O_TRUNC */, 0600);
    if (fd < 0) return -1;
    while (len > 0u) {
        ssize_t n = write(fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            (void)close(fd);
            return -1;
        }
        data += (size_t)n;
        len -= (size_t)n;
    }
    return close(fd);
}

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

static void remove_tree(const char *dir, size_t file_count)
{
    char path[512];
    for (size_t i = 0; i < file_count; i++) {
        (void)snprintf(path, sizeof(path), "%s/u%zu.service", dir, i);
        (void)unlink(path);
        (void)snprintf(path, sizeof(path), "%s/u%zu.socket", dir, i);
        (void)unlink(path);
        (void)snprintf(path, sizeof(path), "%s/u%zu.timer", dir, i);
        (void)unlink(path);
    }
    (void)snprintf(path, sizeof(path), "%s/control.sock", dir);
    (void)unlink(path);
    (void)snprintf(path, sizeof(path), "%s/state", dir);
    (void)rmdir(path);
    (void)rmdir(dir);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char dir[] = "/tmp/nexora-runtime-load-fuzz-XXXXXX";
    char state[sizeof(dir) + 8];
    char control[sizeof(dir) + 16];
    nx_runtime runtime;
    size_t file_count;
    size_t offset;
    size_t remaining;
    size_t i;
    nx_error err;

    if (size < 3u) return 0;
    file_count = 1u + (size_t)(data[0] % NX_RUNTIME_FUZZ_FILES);
    if (size < 1u + file_count) return 0;
    if (mkdtemp(dir) == NULL) return 0;
    (void)snprintf(state, sizeof(state), "%s/state", dir);
    (void)mkdir(state, 0700);
    (void)snprintf(control, sizeof(control), "%s/control.sock", dir);

    /* One type byte per file, then the remaining bytes are split evenly. */
    remaining = size > (1u + file_count) ? size - 1u - file_count : 0u;
    offset = 1u + file_count;
    for (i = 0; i < file_count; i++) {
        size_t share = remaining / (file_count - i);
        unsigned type = data[1u + i] & 3u;
        if (type >= 3u) type = 2u;
        if (write_segment(dir, i, type, data + offset, share) != 0) {
            remove_tree(dir, i + 1u);
            return 0;
        }
        offset += share;
        remaining -= share;
    }

    nx_runtime_init(&runtime);
    err = nx_runtime_load(&runtime, dir, state, "none", control);
    if (err == NX_OK) {
        if (!runtime.loaded) __builtin_trap();
        if (nx_runtime_service_count(&runtime) > NX_UNIT_MAX) __builtin_trap();
    } else if (runtime.loaded) {
        __builtin_trap();
    }
    nx_runtime_close(&runtime);
    if (runtime.loaded) __builtin_trap();

    /* A rejected load must leave a reusable runtime object: after close(), a
     * fixed valid lifetime has to load without inheriting the failed one. */
    if (err != NX_OK) {
        char valid[] = "/tmp/nexora-runtime-valid-fuzz-XXXXXX";
        char vstate[sizeof(valid) + 8];
        char vapp[sizeof(valid) + 16];
        if (mkdtemp(valid) != NULL) {
            (void)snprintf(vstate, sizeof(vstate), "%s/state", valid);
            (void)snprintf(vapp, sizeof(vapp), "%s/app.service", valid);
            (void)mkdir(vstate, 0700);
            if (write_text(valid, "app.service",
                           "[Service]\nType=simple\nExecStart=/bin/true\n") == 0) {
                nx_runtime retry;
                nx_runtime_init(&retry);
                if (nx_runtime_load(&retry, valid, vstate, "none", NULL) != NX_OK)
                    __builtin_trap();
                if (!retry.loaded) __builtin_trap();
                nx_runtime_close(&retry);
                if (retry.loaded) __builtin_trap();
            }
            (void)unlink(vapp);
            (void)rmdir(vstate);
            (void)rmdir(valid);
        }
    }
    remove_tree(dir, file_count);
    return 0;
}
