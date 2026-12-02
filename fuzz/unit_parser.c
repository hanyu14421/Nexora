#define _POSIX_C_SOURCE 200809L
#include "nexora/config/unit.h"
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

/* Exercise the public pathname-based parser using a private temporary file. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char path[] = "/tmp/nexora-unit-fuzz-XXXXXX";
    nx_unit unit;
    nx_unit_diag diag;
    int fd;
    size_t written = 0;

    if (size > 32768u) return 0;
    fd = mkstemp(path);
    if (fd < 0) return 0;
    while (written < size) {
        ssize_t n = write(fd, data + written, size - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            (void)close(fd);
            (void)unlink(path);
            return 0;
        }
        written += (size_t)n;
    }
    if (close(fd) != 0) {
        (void)unlink(path);
        return 0;
    }
    nx_unit_init(&unit);
    (void)nx_unit_parse_file(path, &unit, &diag);
    (void)unlink(path);
    return 0;
}
