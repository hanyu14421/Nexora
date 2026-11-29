#define _POSIX_C_SOURCE 200809L

#include "recovery-prompt.h"

#include "nexora/pid1/signal.h"
#include "nexora/runtime/runtime.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NX_RECOVERY_PROMPT_TIMEOUT_MS 30000u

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

static uint64_t monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int read_choice(int fd)
{
    struct pollfd pfd;
    char line[16];
    uint64_t start = monotonic_ms();
    uint64_t deadline;

    if (start == 0) {
        start = (uint64_t)time(NULL) * 1000u;
        if (start == 0) {
            start = 1;
        }
    }
    deadline = start + NX_RECOVERY_PROMPT_TIMEOUT_MS;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    for (;;) {
        uint64_t now;
        uint64_t remaining;
        int wait_ms;
        int ready;

        /* A pending PID 1 shutdown must win over the interactive menu. */
        if (nx_pid1_signal_peek() != 0) {
            return NX_RECOVERY_PROMPT_ABORTED;
        }
        now = monotonic_ms();
        if (now == 0) {
            now = (uint64_t)time(NULL) * 1000u;
            if (now == 0) {
                now = start;
            }
        }
        if (now >= deadline) {
            return 0;
        }
        remaining = deadline - now;
        wait_ms = remaining > 1000u ? 1000 : (int)remaining;
        ready = poll(&pfd, 1, wait_ms);
        if (ready < 0) {
            if (errno == EINTR) {
                continue; /* recompute deadline and check pending signal */
            }
            return 0;
        }
        if (ready == 0) {
            continue;
        }
        /* The signal may have arrived after poll() returned but before we
         * consume the user's choice; lifecycle shutdown still wins. */
        if (nx_pid1_signal_peek() != 0) {
            return NX_RECOVERY_PROMPT_ABORTED;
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
