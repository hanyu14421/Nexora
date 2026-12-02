#define _POSIX_C_SOURCE 200809L
#include "nexora/config/env_expand.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Exercise nx_env_expand() with bounded text, truncating output, and both
 * valid and deliberately inconsistent entry tables. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const entries[] = {"A=alpha", "EMPTY=", "LONG=0123456789abcdef"};
    char input[4097];
    char out[64];
    nx_unit_diag diag;
    size_t copy;
    size_t entry_count;
    const char *const *table;

    if (size == 0u) return 0;
    copy = size > sizeof(input) - 1u ? sizeof(input) - 1u : size;
    memcpy(input, data, copy);
    input[copy] = '\0';

    table = (data[0] & 1u) != 0u ? NULL : entries;
    entry_count = (size_t)((data[0] >> 1u) % 4u);
    memset(&diag, 0, sizeof(diag));
    memset(out, 'X', sizeof(out));

    if (nx_env_expand(input, out, sizeof(out), 7, table, entry_count, &diag) == NX_OK) {
        assert(memchr(out, '\0', sizeof(out)) != NULL);
    }
    return 0;
}
