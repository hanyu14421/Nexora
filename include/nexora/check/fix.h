/* Safe syntax repair for Unit files.
 *
 * This layer only normalises lexical structure: section names, directive
 * names, separators and line endings. It never invents required directives,
 * removes duplicate directives, changes values or repairs dependencies; those
 * are semantic decisions and stay errors for a human to resolve.
 *
 * The caller decides when to run it (`nx verify --fix`); the checker itself
 * remains read-only.
 */
#ifndef NEXORA_CHECK_FIX_H
#define NEXORA_CHECK_FIX_H

#include <stddef.h>
#include <stdio.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_FIX_ERROR_MAX 220

typedef struct {
    size_t files;         /* unit files considered */
    size_t changed_files; /* files rewritten */
    size_t changes;       /* individual corrections, including line endings */
    size_t skipped;       /* paths ignored because they are not unit files */
    size_t errors;        /* files that could not be read or rewritten */
    char error[NX_FIX_ERROR_MAX];
} nx_fix_summary;

/* Repair a unit file or every *.service, *.socket or *.timer directly under a
 * directory. When log is non-NULL, each applied correction is printed as
 *   fixed FILE:LINE: reason
 * A read or write failure increments summary->errors and leaves the file
 * untouched; other files continue. */
nx_error nx_check_fix_path(const char *path, nx_fix_summary *summary, FILE *log);

/* Test seam for the durable temporary-file write path. The hook replaces the
 * fsync call only; production leaves it NULL. */
typedef int (*nx_fix_fsync_hook)(int fd);
void nx_fix_set_fsync_hook(nx_fix_fsync_hook hook);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_CHECK_FIX_H */
