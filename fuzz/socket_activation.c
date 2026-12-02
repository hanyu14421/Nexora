#define _POSIX_C_SOURCE 200809L
#include "nexora/activation/socket.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* Controlled socket activation lifecycle. Endpoints are private Unix paths;
 * input only selects Accept mode, endpoint count, connection count and close
 * ordering. No fuzzer-controlled address, command or internal state write. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int write_unit(const char *dir, const char *body)
{
    char path[512];
    FILE *f;

    (void)snprintf(path, sizeof(path), "%s/app.socket", dir);
    f = fopen(path, "w");
    if (f == NULL) return -1;
    if (fputs(body, f) == EOF) {
        (void)fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

static int connect_unix(const char *path)
{
    struct sockaddr_un addr;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if (fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static void remove_tree(const char *dir, const char *s0, const char *s1, int clients[2])
{
    char unit[512];
    for (int i = 0; i < 2; i++) {
        if (clients[i] >= 0) (void)close(clients[i]);
    }
    (void)snprintf(unit, sizeof(unit), "%s/app.socket", dir);
    (void)unlink(unit);
    (void)unlink(s0);
    (void)unlink(s1);
    (void)rmdir(dir);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char dir[] = "/tmp/nexora-socket-activation-fuzz-XXXXXX";
    char s0[sizeof(dir) + 16];
    char s1[sizeof(dir) + 16];
    char body[512];
    nx_activation act;
    nx_activation_request req;
    nx_unit_diag diag;
    bool accept;
    bool ready = false;
    size_t endpoints;
    unsigned clients_wanted;
    int clients[2] = {-1, -1};
    nx_error err;

    if (size < 4u || mkdtemp(dir) == NULL) return 0;
    (void)snprintf(s0, sizeof(s0), "%s/s0.sock", dir);
    (void)snprintf(s1, sizeof(s1), "%s/s1.sock", dir);
    accept = (data[0] & 1u) != 0;
    endpoints = 1u + (size_t)(data[1] % 2u);
    clients_wanted = 1u + (unsigned)(data[2] % 2u);

    if (endpoints == 2u) {
        (void)snprintf(body, sizeof(body),
                       "[Socket]\nListenStream=%s\nListenStream=%s\n%sService=app\n",
                       s0, s1, accept ? "Accept=yes\n" : "");
    } else {
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\n%sService=app\n",
                       s0, accept ? "Accept=yes\n" : "");
    }
    if (write_unit(dir, body) != 0) {
        remove_tree(dir, s0, s1, clients);
        return 0;
    }

    nx_activation_init(&act);
    err = nx_activation_load_dir(&act, dir, &diag);
    if (err != NX_OK) {
        nx_activation_close(&act);
        remove_tree(dir, s0, s1, clients);
        return 0;
    }
    if (nx_activation_prepare(&act) != NX_OK) {
        if (act.socket_count != 0) __builtin_trap();
        if (access(s0, F_OK) == 0) __builtin_trap();
        nx_activation_close(&act);
        remove_tree(dir, s0, s1, clients);
        return 0;
    }
    if (act.socket_count != endpoints) __builtin_trap();

    for (unsigned i = 0; i < clients_wanted; i++) {
        clients[i] = connect_unix(s0);
        if (clients[i] < 0) break;
    }
    if (clients[0] < 0) {
        (void)access(s0, F_OK);
        nx_activation_close(&act);
        remove_tree(dir, s0, s1, clients);
        return 0;
    }

    err = nx_activation_wait(&act, 0, &req, &ready);
    if (err != NX_OK || !ready) {
        nx_activation_packet_close(&req);
        nx_activation_close(&act);
        remove_tree(dir, s0, s1, clients);
        return 0;
    }
    if (accept) {
        if (req.kind != NX_ACTIVATION_CONNECTION) __builtin_trap();
        if (req.fd_count != 1) __builtin_trap();
    } else {
        if (req.kind != NX_ACTIVATION_SERVICE) __builtin_trap();
        if (req.fd_count != endpoints) __builtin_trap();
        if (req.fd_count > NX_ACTIVATION_FD_MAX) __builtin_trap();
    }
    for (size_t i = 0; i < req.fd_count; i++) {
        int flags;

        if (req.fds[i] < 0) __builtin_trap();
        flags = fcntl(req.fds[i], F_GETFD);
        if (flags < 0 || (flags & FD_CLOEXEC) == 0) __builtin_trap();
    }

    /* Exercise rearm and generation-checked backpressure before teardown. */
    nx_activation_rearm(&act, "app");
    if (act.socket_count > 0) {
        uint64_t generation = act.sockets[0].generation;
        if (nx_activation_set_backpressure_endpoint(&act, 0, generation, true) != NX_OK)
            __builtin_trap();
        if (nx_activation_set_backpressure_endpoint(&act, 0, generation, false) != NX_OK)
            __builtin_trap();
        if (nx_activation_set_backpressure_endpoint(&act, 0, generation + 1u, true) == NX_OK)
            __builtin_trap();
    }

    switch (data[3] % 3u) {
    case 0:
        nx_activation_packet_close(&req);
        nx_activation_packet_close(&req);
        (void)nx_activation_close(&act);
        nx_activation_packet_close(&req);
        break;
    case 1:
        (void)nx_activation_close(&act);
        nx_activation_packet_close(&req);
        nx_activation_packet_close(&req);
        break;
    default:
        nx_activation_packet_close(&req);
        (void)nx_activation_close(&act);
        (void)nx_activation_close(&act);
        break;
    }

    if (act.socket_count != 0) __builtin_trap();
    if (access(s0, F_OK) == 0 || access(s1, F_OK) == 0) __builtin_trap();
    remove_tree(dir, s0, s1, clients);
    return 0;
}
