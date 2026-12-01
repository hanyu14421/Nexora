#define _POSIX_C_SOURCE 200809L
#include "nexora/config/unit.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Build an isolated directory with up to four .service files, then load it. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int write_segment(const char *dir, size_t index, const uint8_t *data, size_t len)
{
    char path[512];
    int fd;

    (void)snprintf(path, sizeof(path), "%s/u%zu.service", dir, index);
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

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char dir[] = "/tmp/nexora-unit-dir-fuzz-XXXXXX";
    nx_unit units[4];
    nx_unit_diag diag;
    size_t file_count;
    size_t count = 0;
    size_t i;
    size_t offset = 0;
    size_t remaining;

    if (size == 0u || mkdtemp(dir) == NULL) return 0;
    file_count = 1u + (size_t)(data[0] % 4u);
    remaining = size - 1u;
    data++;
    for (i = 0; i < file_count; i++) {
        size_t share = remaining / (file_count - i);
        if (write_segment(dir, i, data + offset, share) != 0) break;
        offset += share;
        remaining -= share;
    }
    for (i = 0; i < 4u; i++) nx_unit_init(&units[i]);
    (void)nx_unit_load_dir(dir, units, 4u, &count, &diag);
    if (count > 4u) __builtin_trap();

    for (i = 0; i < file_count; i++) {
        char path[512];
        (void)snprintf(path, sizeof(path), "%s/u%zu.service", dir, i);
        (void)unlink(path);
    }
    (void)rmdir(dir);
    return 0;
}
