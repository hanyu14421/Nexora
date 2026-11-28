#ifndef NEXORA_CHECK_FIX_INTERNAL_H
#define NEXORA_CHECK_FIX_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>

#define NX_FIX_NAME_MAX 64
#define NX_FIX_REASON_MAX 96

typedef struct {
    const char *name;
    const char *const *keys;
    size_t key_count;
} nx_section_spec;

bool nx_fix_line(const char *line, const nx_section_spec **current, char *out, size_t cap,
                 char *reason, size_t reason_cap);

#endif
