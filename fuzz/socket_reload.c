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

/* Transactional online reload over a private temporary directory. Input only
 * selects a bounded configuration shape and reload ordering; addresses are
 * fixed Unix paths under mkdtemp, never fuzzer-controlled network endpoints. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static size_t count_open_fds(void)
{
    size_t count = 0;
    int fd;
    for (fd = 0; fd < 1024; fd++) {
        if (fcntl(fd, F_GETFD) >= 0) count++;
    }
    return count;
}

static int write_socket(const char *dir, unsigned variant)
{
    char path[512];
    char a[400];
    char b[400];
    char body[1400];
    FILE *f;

    (void)snprintf(path, sizeof(path), "%s/app.socket", dir);
    (void)snprintf(a, sizeof(a), "%s/a.sock", dir);
    (void)snprintf(b, sizeof(b), "%s/b.sock", dir);
    switch (variant) {
    case 0:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nService=app.service\n", a);
        break;
    case 1:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nListenStream=%s\nService=app.service\n", a, b);
        break;
    case 2:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nListenStream=%s\nMaxConnections=1\nService=app.service\n", a, b);
        break;
    case 3:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nAccept=yes\nService=app.service\n", a);
        break;
    case 4:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nListenStream=%s\nService=app.service\n", a, a);
        break;
    case 5:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nListenStream=%s/blocker/b.sock\nService=app.service\n", a, dir);
        break;
    case 6:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=\nService=app.service\n");
        break;
    default:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nAccept=maybe\nService=app.service\n", a);
        break;
    }
    f = fopen(path, "w");
    if (f == NULL) return -1;
    if (fputs(body, f) == EOF || fclose(f) != 0) return -1;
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

static nx_socket_runtime *find_socket(nx_activation *act, const char *path)
{
    size_t i;
    for (i = 0; i < act->socket_count; i++) {
        if (strcmp(act->sockets[i].unix_path, path) == 0) return &act->sockets[i];
    }
    return NULL;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char dir[] = "/tmp/nexora-socket-reload-fuzz-XXXXXX";
    char a[sizeof(dir) + 16];
    char b[sizeof(dir) + 16];
    nx_activation act;
    nx_unit_diag diag;
    unsigned mode;
    unsigned initial;
    int old_fd;
    uint64_t old_gen;
    nx_error err;
    size_t base;
    int conn;

    if (size < 1u || mkdtemp(dir) == NULL) return 0;
    base = count_open_fds();
    mode = data[0] % 8u;
    initial = (mode == 2u) ? 1u : 0u;
    (void)snprintf(a, sizeof(a), "%s/a.sock", dir);
    (void)snprintf(b, sizeof(b), "%s/b.sock", dir);
    if (write_socket(dir, initial) != 0) {
        (void)rmdir(dir);
        return 0;
    }

    nx_activation_init(&act);
    err = nx_activation_load_dir(&act, dir, &diag);
    if (err != NX_OK || nx_activation_prepare(&act) != NX_OK) {
        nx_activation_close(&act);
        (void)unlink(a);
        (void)unlink(b);
        (void)rmdir(dir);
        return 0;
    }
    if (find_socket(&act, a) == NULL) __builtin_trap();
    old_fd = find_socket(&act, a)->fd;
    old_gen = find_socket(&act, a)->generation;

    if (mode == 5u) {
        char blocker[sizeof(dir) + 16];
        FILE *f;
        (void)snprintf(blocker, sizeof(blocker), "%s/blocker", dir);
        f = fopen(blocker, "w");
        if (f == NULL) __builtin_trap();
        (void)fclose(f);
    }
    if (write_socket(dir, mode == 0u ? 0u : (mode == 2u ? 0u : mode)) != 0) {
        nx_activation_close(&act);
        (void)rmdir(dir);
        return 0;
    }
    err = nx_activation_reload(&act, dir, &diag);

    if (mode == 0u || mode == 1u || mode == 2u || mode == 3u) {
        if (err != NX_OK) __builtin_trap();
        if (find_socket(&act, a) == NULL) __builtin_trap();
        if (find_socket(&act, a)->fd != old_fd) __builtin_trap();
        if (find_socket(&act, a)->generation != old_gen) __builtin_trap();
        if (mode == 1u || mode == 2u) {
            if (mode == 1u && find_socket(&act, b) == NULL) __builtin_trap();
            if (mode == 2u && find_socket(&act, b) != NULL) __builtin_trap();
            if (mode == 2u && access(b, F_OK) == 0) __builtin_trap();
        }
        conn = connect_unix(a);
        if (conn < 0) __builtin_trap();
        (void)close(conn);
        if (mode == 1u) {
            conn = connect_unix(b);
            if (conn < 0) __builtin_trap();
            (void)close(conn);
        }
    } else {
        nx_socket_runtime *s;
        if (err == NX_OK) __builtin_trap();
        s = find_socket(&act, a);
        if (s == NULL || s->fd != old_fd) __builtin_trap();
        conn = connect_unix(a);
        if (conn < 0) __builtin_trap();
        (void)close(conn);
    }

    nx_activation_close(&act);
    if (access(a, F_OK) == 0 || access(b, F_OK) == 0) __builtin_trap();
    if (mode == 5u) {
        char blocker[sizeof(dir) + 16];
        (void)snprintf(blocker, sizeof(blocker), "%s/blocker", dir);
        (void)unlink(blocker);
    }
    (void)rmdir(dir);
    if (count_open_fds() != base) __builtin_trap();
    return 0;
}
