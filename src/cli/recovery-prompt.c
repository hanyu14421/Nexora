#define _POSIX_C_SOURCE 200809L

#include "recovery-prompt.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define NX_RECOVERY_PROMPT_TIMEOUT_MS 30000

static int open_console_read(void)
{
    const char *paths[] = {"/dev/console", "/dev/tty"};
    int fd = -1;

    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        do {
            fd = open(paths[i], O_RDONLY | O_NOCTTY | O_CLOEXEC);
        } while (fd < 0 && errno == EINTR);
        if (fd >= 0) {
            return fd;
        }
    }
    return -1;
}

static int read_choice(int fd)
{
    struct pollfd pfd;
    char line[16];
    int timeout_ms = NX_RECOVERY_PROMPT_TIMEOUT_MS;

    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    while (timeout_ms > 0) {
        int ready = poll(&pfd, 1, 1000);

        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return 0;
        }
        if (ready == 0) {
            timeout_ms -= 1000;
            continue;
        }
        if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) == 0) {
            continue;
        }
        ssize_t n = read(fd, line, sizeof(line) - 1);
        if (n <= 0) {
            return 0;
        }
        line[n] = '\0';
        for (ssize_t i = 0; i < n; i++) {
            if (!isspace((unsigned char)line[i])) {
                return tolower((unsigned char)line[i]);
            }
        }
        return 0;
    }
    return 0;
}

int nx_recovery_prompt_console(void *ctx, const char *reason, bool recovery_available)
{
    nx_pid1_console *console = ctx;
    int fd;
    int choice;

    if (console == NULL) {
        return recovery_available ? 'e' : 'p';
    }
    fd = open_console_read();
    if (fd < 0) {
        /* Headless or console without a readable side: keep the previous
         * automatic behavior instead of blocking PID 1 forever. */
        return recovery_available ? 'e' : 'p';
    }
    nx_pid1_console_write(console, "\n[recovery] %s\n", reason == NULL ? "boot failed" :
                                                                     reason);
    if (recovery_available) {
        nx_pid1_console_write(console, "[e]nter recovery  [r]eboot  [p]oweroff  [h]alt: ");
    } else {
        nx_pid1_console_write(console, "[r]eboot  [p]oweroff  [h]alt: ");
    }
    choice = read_choice(fd);
    (void)close(fd);
    if (choice == 0) {
        return recovery_available ? 'e' : 'p'; /* timeout/invalid: conservative fallback */
    }
    if (choice == 'e' && !recovery_available) {
        return 'p';
    }
    return choice;
}
