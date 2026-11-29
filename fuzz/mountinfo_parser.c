#include "nexora/environment/mountinfo.h"
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_mountinfo_info info;
    char *input;
    if (size > 65536u) return 0;
    input = malloc(size + 1u);
    if (input == NULL) return 0;
    if (size != 0) memcpy(input, data, size);
    input[size] = '\0';
    nx_mountinfo_info_init(&info);
    (void)nx_mountinfo_parse(input, &info);
    free(input);
    return 0;
}
