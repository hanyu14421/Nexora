/* PID 1 boot console.
 *
 * Boot progress must be visible on the controlling terminal even when the
 * regular log sink is a file. This writer prefers /dev/console, falls back to
 * /dev/tty, and finally to stderr; it never installs a controlling terminal. */
#ifndef NEXORA_PID1_CONSOLE_H
#define NEXORA_PID1_CONSOLE_H

#include <stdbool.h>

#include "nexora/common/error.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int fd;
    bool owns_fd;
} nx_pid1_console;

/* path == NULL selects the default console chain. An explicit path only
 * accepts that exact destination so tests and operators get a hard failure
 * instead of silently writing somewhere else. */
nx_error nx_pid1_console_open(nx_pid1_console *console, const char *path);
void nx_pid1_console_close(nx_pid1_console *console);
void nx_pid1_console_write(nx_pid1_console *console, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
;

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_PID1_CONSOLE_H */
