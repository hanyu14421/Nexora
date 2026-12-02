#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* Socket Unit parser and lifecycle. Mode 0 feeds arbitrary bytes to the
 * production parse_file entry but never binds. Fixed modes use private Unix
 * paths under mkdtemp so parse success, prepare failure and close cleanup can
 * be asserted without touching host network addresses. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int write_file(const char *path_arg, const char *body, size_t len)
{
    FILE *f = fopen(path_arg, "w");
    if (f == NULL) return -1;
    if (fwrite(body, 1, len, f) != len || fclose(f) != 0) return -1;
    return 0;
}

static int connect_unix(const char *path)
{
    struct sockaddr_un sa;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    (void)snprintf(sa.sun_path, sizeof(sa.sun_path), "%.107s", path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static void raw_parse(const char *path, const uint8_t *data, size_t size)
{
    nx_socket_unit unit;
    nx_unit_diag diag;
    char body[4096];

    if (size > sizeof(body)) size = sizeof(body);
    memcpy(body, data, size);
    if (write_file(path, body, size) != 0) return;
    memset(&unit, 0, sizeof(unit));
    if (nx_socket_unit_parse_file(path, &unit, &diag) != NX_OK) return;
    if (unit.endpoint_count > NX_SOCKET_ENDPOINT_MAX) __builtin_trap();
    if (strnlen(unit.name, sizeof(unit.name)) >= sizeof(unit.name)) __builtin_trap();
    for (size_t i = 0; i < unit.endpoint_count; i++) {
        if (strnlen(unit.endpoints[i].address, sizeof(unit.endpoints[i].address)) >=
            sizeof(unit.endpoints[i].address)) {
            __builtin_trap();
        }
    }
}

static int template_body(const char *dir, unsigned mode, char *body, size_t cap)
{
    char a[420];
    char b[420];
    char c[420];
    (void)snprintf(a, sizeof(a), "%s/a.sock", dir);
    (void)snprintf(b, sizeof(b), "%s/b.sock", dir);
    (void)snprintf(c, sizeof(c), "%s/blocker/b.sock", dir);
    switch (mode) {
    case 0:
        (void)snprintf(body, cap, "[Socket]\nListenStream=%s\nService=app.service\n", a);
        return 0;
    case 1:
        (void)snprintf(body, cap, "[Socket]\nListenStream=\nService=app.service\n");
        return -1;
    case 2:
        (void)snprintf(body, cap, "[Socket]\nListenStream=%s\nListenStream=%s\nService=app.service\n", a, a);
        return -1;
    case 3:
        (void)snprintf(body, cap, "[Socket]\nListenStream=%s\nListenStream=%s\nListenStream=%s/c\nListenStream=%s/d\nListenStream=%s/e\nService=app.service\n", a, b, dir, dir, dir);
        return -1;
    case 4:
        (void)snprintf(body, cap, "[Socket]\nListenStream=%s\nAccept=yes\nMaxConnections=abc\nService=app.service\n", a);
        return -1;
    case 5:
        (void)snprintf(body, cap, "[Socket]\nListenStream=%s\nService=app.service\n", c);
        return 1; /* parses, parent is a regular file: prepare must fail */
    case 6:
        (void)snprintf(body, cap, "[Socket]\nListenStream=%s\nUnknownOption=value\nService=app.service\n", a);
        return -1;
    case 7:
        (void)snprintf(body, cap, "[Socket]\nListenStream=%s\nAccept=maybe\nService=app.service\n", a);
        return -1;
    default:
        (void)snprintf(body, cap, "[Socket]\nListenStream=%s\nService=app.service\n", a);
        return 0;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char dir[] = "/tmp/nexora-socket-unit-fuzz-XXXXXX";
    char a[sizeof(dir) + 16];
    char blocker[sizeof(dir) + 16];
    char unit_path[sizeof(dir) + 32];
    nx_activation act;
    nx_activation_request req;
    nx_unit_diag diag;
    nx_socket_unit unit;
    char body[1400];
    bool ready = false;
    int client = -1;
    unsigned mode;
    int expectation;

    if (size < 1u || mkdtemp(dir) == NULL) return 0;
    (void)snprintf(a, sizeof(a), "%s/a.sock", dir);
    (void)snprintf(blocker, sizeof(blocker), "%s/blocker", dir);
    (void)snprintf(unit_path, sizeof(unit_path), "%s/app.socket", dir);
    mode = data[0] % 10u;

    if (data[0] == 0u) {
        raw_parse(unit_path, data + 1, size - 1u);
        (void)unlink(unit_path);
        (void)unlink(a);
        (void)rmdir(dir);
        return 0;
    }

    if (mode == 5u) {
        FILE *f = fopen(blocker, "w");
        if (f == NULL) __builtin_trap();
        (void)fclose(f);
    }
    expectation = template_body(dir, mode, body, sizeof(body));
    if (expectation != -1 && expectation != 0 && expectation != 1) __builtin_trap();
    if (write_file(unit_path, body, strlen(body)) != 0) __builtin_trap();

    nx_activation_init(&act);
    memset(&unit, 0, sizeof(unit));
    if (nx_socket_unit_parse_file(unit_path, &unit, &diag) != NX_OK) {
        if (expectation != -1) __builtin_trap();
    } else if (nx_activation_load_dir(&act, dir, &diag) != NX_OK) {
        if (expectation != -1) __builtin_trap();
    } else if (nx_activation_prepare(&act) != NX_OK) {
        if (expectation == 0) __builtin_trap();
        if (act.socket_count != 0) __builtin_trap();
        if (access(a, F_OK) == 0) __builtin_trap();
        nx_activation_close(&act);
        if (mode == 5u) (void)unlink(blocker);
        (void)unlink(unit_path);
        (void)unlink(a);
        (void)rmdir(dir);
        return 0;
    } else {
        if (expectation != 0) __builtin_trap();
        if (act.socket_count != 1) __builtin_trap();
        client = connect_unix(a);
        if (client < 0) __builtin_trap();
        if (nx_activation_wait(&act, 50, &req, &ready) != NX_OK || !ready) __builtin_trap();
        nx_activation_packet_close(&req);
        (void)close(client);
    }

    nx_activation_close(&act);
    if (access(a, F_OK) == 0) __builtin_trap();
    if (mode == 5u) (void)unlink(blocker);
    (void)unlink(unit_path);
    (void)unlink(a);
    (void)rmdir(dir);
    return 0;
}
