/* nx ctl: talk to the unified runtime's NXIPC/1 control socket.
 *
 * This is the client half of the runtime control plane. It never loads Unit
 * files, opens listeners or signals processes itself: `start`, `stop`,
 * `restart` and `reload` are forwarded to nx-runtime so the manager stays the
 * single lifecycle owner. Responses are printed verbatim, which keeps the
 * wire contract visible and makes protocol regressions easy to spot.
 */
#define _POSIX_C_SOURCE 200809L
#include "nx-ctl.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#define NX_CTL_PATH_MAX 4096
#define NX_CTL_LINE_MAX 1024
#define NX_CTL_TIMEOUT_MS 2000

static volatile sig_atomic_t g_stop;
static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}
static void usage(FILE *out, const char *argv0)
{
    (void)fprintf(out,
                  "usage: %s [--control=PATH | --unit-dir=DIR | --state-dir=DIR] COMMAND\n"
                  "\n"
                  "commands:\n"
                  "  ping                 check that the runtime is reachable\n"
                  "  list                 list services, sockets and timers\n"
                  "  status UNIT          show one Unit as the runtime sees it\n"
                  "  start UNIT           ask the runtime to start a Unit\n"
                  "  stop UNIT            ask the runtime to stop a Unit\n"
                  "  restart UNIT         ask the runtime to restart a Unit\n"
                  "  reload UNIT          run a service's ExecReload helper\n"
                  "  reload-sockets       re-read .socket files without restarting\n"
                  "  shutdown [ACTION]    orderly stop; ACTION=poweroff|reboot|halt\n"
                  "  recovery             enter the configured recovery service\n"
                  "  subscribe [since=N]  follow runtime events (Ctrl-C to stop)\n"
                  "          --once      print one event, then exit\n"
                  "\n"
                  "The default is ./.nexora-state/control.sock. With --unit-dir=DIR it\n"
                  "becomes DIR/.nexora-state/control.sock, matching nx-runtime's state\n"
                  "default. Options must come before the command. `ctl` never starts,\n"
                  "stops or signals anything by itself; it only speaks NXIPC/1 to the\n"
                  "runtime.\n",
                  argv0);
}
static bool option(const char *arg, const char *prefix, const char **out)
{
    size_t len = strlen(prefix);

    if (strncmp(arg, prefix, len) == 0) {
        *out = arg + len;
        return true;
    }
    return false;
}
static bool join_path(char *out, size_t cap, const char *base, const char *suffix)
{
    size_t base_len = strlen(base);
    size_t suffix_len = strlen(suffix);

    if (base_len + suffix_len >= cap) {
        return false;
    }
    memcpy(out, base, base_len);
    memcpy(out + base_len, suffix, suffix_len + 1u);
    return true;
}
static bool set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);

    if (flags < 0) {
        return false;
    }
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}
static int wait_fd(int fd, short events, int timeout_ms)
{
    struct pollfd pfd;

    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    for (;;) {
        int rc = poll(&pfd, 1, timeout_ms);
        if (rc > 0) {
            return pfd.revents;
        }
        if (rc == 0 || errno != EINTR) {
            return rc == 0 ? 0 : -1;
        }
        if (g_stop) {
            return -1;
        }
    }
}

static int connect_control(const char *path, char *err, size_t err_cap)
{
    struct sockaddr_un addr;
    int fd;
    int rc;

    if (strlen(path) >= sizeof(addr.sun_path)) {
        (void)snprintf(err, err_cap, "control path is too long");
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        (void)snprintf(err, err_cap, "socket: %s", strerror(errno));
        return -1;
    }
    if (!set_nonblock(fd)) {
        (void)snprintf(err, err_cap, "fcntl: %s", strerror(errno));
        (void)close(fd);
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc != 0 && errno == EINPROGRESS) {
        int so_error = 0;
        socklen_t so_len = (socklen_t)sizeof(so_error);

        rc = wait_fd(fd, POLLOUT, NX_CTL_TIMEOUT_MS);
        if (rc <= 0) {
            (void)snprintf(err, err_cap, "connect: timeout");
            (void)close(fd);
            return -1;
        }
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &so_len) != 0 ||
            so_error != 0) {
            (void)snprintf(err, err_cap, "connect: %s",
                           so_error == 0 ? strerror(errno) : strerror(so_error));
            (void)close(fd);
            return -1;
        }
    } else if (rc != 0) {
        (void)snprintf(err, err_cap, "connect: %s", strerror(errno));
        (void)close(fd);
        return -1;
    }
    return fd;
}

static bool send_line(int fd, const char *line, char *err, size_t err_cap)
{
    char buf[NX_CTL_LINE_MAX];
    size_t len = strlen(line);

    if (len + 2u > sizeof(buf)) {
        (void)snprintf(err, err_cap, "request is too long");
        return false;
    }
    memcpy(buf, line, len);
    buf[len++] = '\n';
    buf[len] = '\0';
    while (len > 0) {
        ssize_t n;
        int rc = wait_fd(fd, POLLOUT, NX_CTL_TIMEOUT_MS);

        if (rc <= 0) {
            (void)snprintf(err, err_cap, "send: timeout");
            return false;
        }
        n = send(fd, buf, len, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                continue;
            }
            (void)snprintf(err, err_cap, "send: %s", strerror(errno));
            return false;
        }
        memmove(buf, buf + n, len - (size_t)n);
        len -= (size_t)n;
    }
    return true;
}

typedef struct {
    char buf[NX_CTL_LINE_MAX * 2u];
    size_t len;
} nx_line_reader;

/* Read one newline-delimited response. Bytes after the first newline stay in
 * the reader, because a single recv may deliver LIST's whole response batch. */
static bool read_line(int fd, nx_line_reader *reader, char *out, size_t cap, char *err,
                      size_t err_cap)
{
    size_t i;

    for (i = 0; i < reader->len; i++) {
        if (reader->buf[i] == '\n') {
            size_t line_len = i;

            if (line_len > 0 && reader->buf[line_len - 1u] == '\r') {
                line_len--;
            }
            if (line_len >= cap) {
                (void)snprintf(err, err_cap, "response line is too long");
                return false;
            }
            memcpy(out, reader->buf, line_len);
            out[line_len] = '\0';
            memmove(reader->buf, reader->buf + i + 1u, reader->len - i - 1u);
            reader->len -= i + 1u;
            return true;
        }
    }
    while (reader->len < sizeof(reader->buf)) {
        ssize_t n;

        if (wait_fd(fd, POLLIN, NX_CTL_TIMEOUT_MS) <= 0) {
            (void)snprintf(err, err_cap, "read: timeout");
            return false;
        }
        n = recv(fd, reader->buf + reader->len, sizeof(reader->buf) - reader->len, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                continue;
            }
            (void)snprintf(err, err_cap, "read: %s", strerror(errno));
            return false;
        }
        if (n == 0) {
            (void)snprintf(err, err_cap, "runtime closed the connection");
            return false;
        }
        reader->len += (size_t)n;
        for (i = 0; i < reader->len; i++) {
            if (reader->buf[i] == '\n') {
                size_t line_len = i;

                if (line_len > 0 && reader->buf[line_len - 1u] == '\r') {
                    line_len--;
                }
                if (line_len >= cap) {
                    (void)snprintf(err, err_cap, "response line is too long");
                    return false;
                }
                memcpy(out, reader->buf, line_len);
                out[line_len] = '\0';
                memmove(reader->buf, reader->buf + i + 1u, reader->len - i - 1u);
                reader->len -= i + 1u;
                return true;
            }
        }
    }
    (void)snprintf(err, err_cap, "response line is too long");
    return false;
}

static bool is_welcome(const char *line)
{
    return strncmp(line, "OK welcome ", 11) == 0;
}

static bool is_error(const char *line)
{
    return strncmp(line, "ERR ", 4) == 0;
}

static bool is_end(const char *line)
{
    return strcmp(line, "END") == 0 || strncmp(line, "END ", 4) == 0;
}

static bool unit_arg_ok(const char *unit)
{
    const unsigned char *p = (const unsigned char *)unit;

    if (*p == '\0') {
        return false;
    }
    for (; *p != '\0'; p++) {
        if (isspace(*p) || iscntrl(*p)) {
            return false;
        }
    }
    return true;
}

static bool command_needs_unit(const char *command)
{
    return strcmp(command, "status") == 0 || strcmp(command, "start") == 0 ||
           strcmp(command, "stop") == 0 || strcmp(command, "restart") == 0 ||
           strcmp(command, "reload") == 0;
}

static bool line_field(const char *line, const char *key, char *out, size_t cap)
{
    const char *p = line;
    size_t key_len = strlen(key);

    while ((p = strstr(p, key)) != NULL) {
        if ((p == line || p[-1] == ' ') && cap > 1u) {
            size_t n = 0;
            p += key_len;
            while (p[n] != '\0' && p[n] != ' ' && p[n] != '\n' && n + 1u < cap) {
                out[n] = p[n];
                n++;
            }
            out[n] = '\0';
            return n > 0;
        }
        p += key_len;
    }
    return false;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Control commands are accepted asynchronously so a slow Unit cannot freeze
 * the runtime event loop. Follow the unit's status until its queued job is
 * gone and the requested terminal state is observable. */
static bool wait_async_result(int fd, nx_line_reader *reader, const char *command,
                              const char *unit, uint64_t wait_ms, char *line, size_t cap,
                              char *err, size_t err_cap)
{
    uint64_t deadline = monotonic_ms() + (wait_ms > 0 ? wait_ms : 120000u);

    for (;;) {
        char state[32];
        char busy_text[32];
        uint64_t busy = 0;
        bool done;

        (void)nanosleep(&(struct timespec){0, 50 * 1000 * 1000}, NULL);
        if (monotonic_ms() >= deadline) {
            (void)snprintf(err, err_cap, "timed out waiting for %s to finish", command);
            return false;
        }
        {
            char request[NX_CTL_LINE_MAX];
            (void)snprintf(request, sizeof(request), "status %s", unit);
            if (!send_line(fd, request, err, err_cap)) {
                return false;
            }
        }
        if (!read_line(fd, reader, line, cap, err, err_cap)) {
            return false;
        }
        if (is_error(line)) {
            return false;
        }
        if (!line_field(line, "state=", state, sizeof(state)) ||
            !line_field(line, "busy=", busy_text, sizeof(busy_text))) {
            (void)snprintf(err, err_cap, "status response is missing state/busy");
            return false;
        }
        busy = (uint64_t)strtoull(busy_text, NULL, 10);
        done = strcmp(command, "stop") == 0 ? strcmp(state, "stopped") == 0
                                            : strcmp(state, "running") == 0;
        if (done && busy == 0) {
            return true;
        }
        if (strcmp(state, "failed") == 0 && busy == 0) {
            return false;
        }
        /* A start/restart that ends in STOPPED without work left has failed:
         * waiting for RUNNING until the command deadline only hides it. */
        if (strcmp(command, "stop") != 0 && strcmp(state, "stopped") == 0 && busy == 0) {
            (void)snprintf(err, err_cap, "unit stopped before reaching running");
            return false;
        }
    }
}

int nx_ctl_cli(int argc, char **argv)
{
    const char *control = NULL;
    const char *state_dir = NULL;
    const char *unit_dir = NULL;
    const char *command = NULL;
    const char *unit = NULL;
    bool once = false;
    char path[NX_CTL_PATH_MAX];
    char request[NX_CTL_LINE_MAX];
    char line[NX_CTL_LINE_MAX];
    char err[256];
    int fd;
    int i;
    int result = 0;
    nx_line_reader reader;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(stdout, argv[0]);
            return 0;
        }
        if (option(argv[i], "--control=", &control) ||
            option(argv[i], "--state-dir=", &state_dir) ||
            option(argv[i], "--unit-dir=", &unit_dir)) {
            continue;
        }
        if (strcmp(argv[i], "--once") == 0) {
            once = true;
            continue;
        }
        if (argv[i][0] == '-') {
            (void)fprintf(stderr, "nx ctl: unknown option '%s'\n", argv[i]);
            usage(stderr, argv[0]);
            return 2;
        }
        command = argv[i];
        if (i + 1 < argc) {
            unit = argv[i + 1];
            i++;
        }
        break;
    }
    if (command == NULL) {
        usage(stderr, argv[0]);
        return 2;
    }
    if (strcmp(command, "help") == 0) {
        usage(stdout, argv[0]);
        return 0;
    }
    if (strcmp(command, "ping") != 0 && strcmp(command, "list") != 0 &&
        strcmp(command, "shutdown") != 0 && strcmp(command, "recovery") != 0 &&
        strcmp(command, "subscribe") != 0 && strcmp(command, "reload-sockets") != 0 &&
        !command_needs_unit(command)) {
        (void)fprintf(stderr, "nx ctl: unknown command '%s'\n", command);
        usage(stderr, argv[0]);
        return 2;
    }
    if (command_needs_unit(command)) {
        if (unit == NULL || !unit_arg_ok(unit)) {
            (void)fprintf(stderr, "nx ctl: %s needs a Unit name\n", command);
            return 2;
        }
    } else if (strcmp(command, "shutdown") == 0) {
        if (unit != NULL && (strcmp(unit, "poweroff") != 0 &&
                             strcmp(unit, "reboot") != 0 &&
                             strcmp(unit, "halt") != 0)) {
            (void)fprintf(stderr, "nx ctl: shutdown ACTION must be poweroff|reboot|halt\n");
            return 2;
        }
    } else if (strcmp(command, "subscribe") == 0) {
        if (unit != NULL) {
            const char *p;

            if (strncmp(unit, "since=", 6) != 0) {
                (void)fprintf(stderr, "nx ctl: subscribe only accepts since=N\n");
                return 2;
            }
            p = unit + 6;
            for (; *p != '\0'; p++) {
                if (!isdigit((unsigned char)*p)) {
                    (void)fprintf(stderr, "nx ctl: since= needs a non-negative integer\n");
                    return 2;
                }
            }
        }
    } else if (unit != NULL) {
        (void)fprintf(stderr, "nx ctl: %s does not take an argument\n", command);
        return 2;
    }
    if (once && strcmp(command, "subscribe") != 0) {
        (void)fprintf(stderr, "nx ctl: --once is only valid with subscribe\n");
        return 2;
    }
    if ((control != NULL) + (state_dir != NULL) + (unit_dir != NULL) > 1) {
        (void)fprintf(stderr,
                      "nx ctl: use only one of --control, --unit-dir or --state-dir\n");
        return 2;
    }
    if (control == NULL) {
        if (state_dir != NULL) {
            if (!join_path(path, sizeof(path), state_dir, "/control.sock")) {
                (void)fprintf(stderr, "nx ctl: state directory path is too long\n");
                return 2;
            }
        } else if (unit_dir != NULL) {
            if (!join_path(path, sizeof(path), unit_dir, "/.nexora-state/control.sock")) {
                (void)fprintf(stderr, "nx ctl: unit directory path is too long\n");
                return 2;
            }
        } else {
            (void)snprintf(path, sizeof(path), "%s", "./.nexora-state/control.sock");
        }
        control = path;
    }
    if (strcmp(command, "subscribe") == 0 && unit != NULL) {
        (void)snprintf(request, sizeof(request), "subscribe %s", unit);
    } else if (strcmp(command, "shutdown") == 0 && unit != NULL) {
        (void)snprintf(request, sizeof(request), "shutdown %s", unit);
    } else if (command_needs_unit(command)) {
        (void)snprintf(request, sizeof(request), "%s %s", command, unit);
    } else {
        (void)snprintf(request, sizeof(request), "%s", command);
    }

    reader.len = 0;
    fd = connect_control(control, err, sizeof(err));
    if (fd < 0) {
        (void)fprintf(stderr, "nx ctl: %s: %s\n", control, err);
        return 1;
    }
    if (!send_line(fd, request, err, sizeof(err))) {
        (void)fprintf(stderr, "nx ctl: %s: %s\n", control, err);
        (void)close(fd);
        return 1;
    }
    /* Every connection starts with one welcome line; it is transport
     * framing, not the response to this request. */
    do {
        if (!read_line(fd, &reader, line, sizeof(line), err, sizeof(err))) {
            (void)fprintf(stderr, "nx ctl: %s: %s\n", control, err);
            (void)close(fd);
            return 1;
        }
    } while (is_welcome(line));
    (void)printf("%s\n", line);
    if (is_error(line)) {
        result = 1;
    }
    if (result == 0 && (strcmp(command, "start") == 0 || strcmp(command, "stop") == 0 ||
                        strcmp(command, "restart") == 0)) {
        char wait_text[32];
        uint64_t wait_ms = 0;

        if (line_field(line, "wait_ms=", wait_text, sizeof(wait_text))) {
            wait_ms = (uint64_t)strtoull(wait_text, NULL, 10);
        }
        if (!wait_async_result(fd, &reader, command, unit, wait_ms, line, sizeof(line), err,
                               sizeof(err))) {
            (void)fprintf(stderr, "nx ctl: %s\n", err);
            result = 1;
        } else {
            (void)printf("%s\n", line);
        }
    }
    if (strcmp(command, "list") == 0 && result == 0) {
        for (;;) {
            if (!read_line(fd, &reader, line, sizeof(line), err, sizeof(err))) {
                (void)fprintf(stderr, "nx ctl: %s: %s\n", control, err);
                result = 1;
                break;
            }
            if (is_end(line)) {
                break;
            }
            (void)printf("%s\n", line);
            if (is_error(line)) {
                result = 1;
            }
        }
    }
    if (strcmp(command, "subscribe") == 0 && result == 0) {
        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        (void)sigaction(SIGINT, &sa, NULL);
        (void)sigaction(SIGTERM, &sa, NULL);
        for (;;) {
            if (!read_line(fd, &reader, line, sizeof(line), err, sizeof(err))) {
                if (g_stop) {
                    break;
                }
                if (strstr(err, "timeout") != NULL && !once) {
                    continue;
                }
                if (strstr(err, "timeout") != NULL) {
                    (void)fprintf(stderr, "nx ctl: timed out waiting for an event\n");
                } else {
                    (void)fprintf(stderr, "nx ctl: %s: %s\n", control, err);
                }
                result = 1;
                break;
            }
            (void)printf("%s\n", line);
            (void)fflush(stdout);
            if (once || is_error(line)) {
                result = is_error(line) ? 1 : 0;
                break;
            }
        }
    }
    (void)close(fd);
    return result;
}
