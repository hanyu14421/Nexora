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
 * selects a bounded configuration shape and reload sequence; addresses are
 * fixed Unix paths under mkdtemp, never fuzzer-controlled network endpoints.
 * The deeper modes cover listener reuse, removal/rebuild generation changes,
 * reordering, an in-flight activation request, recovery after a failed reload,
 * and repeated add/remove cycles. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    char a[420];
    char b[420];
    char blocker[420];
} reload_paths;

static size_t count_open_fds(void)
{
    size_t count = 0;
    int fd;
    for (fd = 0; fd < 1024; fd++) {
        if (fcntl(fd, F_GETFD) >= 0) count++;
    }
    return count;
}

static void remove_file(const char *dir, const char *name)
{
    char path[512];
    (void)snprintf(path, sizeof(path), "%s/%s", dir, name);
    (void)unlink(path);
}

static int write_socket(const char *dir, unsigned variant)
{
    char path[512];
    char body[1400];
    FILE *f;

    (void)snprintf(path, sizeof(path), "%s/app.socket", dir);
    switch (variant) {
    case 0:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/a.sock\nService=app.service\n", dir);
        break;
    case 1:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/a.sock\nListenStream=%s/b.sock\nService=app.service\n", dir, dir);
        break;
    case 2:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/a.sock\nListenStream=%s/b.sock\nMaxConnections=1\nService=app.service\n", dir, dir);
        break;
    case 3:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/a.sock\nAccept=yes\nService=app.service\n", dir);
        break;
    case 4:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/a.sock\nListenStream=%s/a.sock\nService=app.service\n", dir, dir);
        break;
    case 5:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/a.sock\nListenStream=%s/blocker/b.sock\nService=app.service\n", dir, dir);
        break;
    case 6:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=\nService=app.service\n");
        break;
    case 7:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/a.sock\nAccept=maybe\nService=app.service\n", dir);
        break;
    case 8:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/b.sock\nService=app.service\n", dir);
        break;
    case 9:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/b.sock\nListenStream=%s/a.sock\nMaxConnections=1\nService=app.service\n", dir, dir);
        break;
    default:
        (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s/b.sock\nListenStream=%s/a.sock\nService=app.service\n", dir, dir);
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

static void require_fd_closed(int fd)
{
    if (fd >= 0 && fcntl(fd, F_GETFD) != -1) __builtin_trap();
}

static void require_connect(const char *path)
{
    int fd = connect_unix(path);
    if (fd < 0) __builtin_trap();
    (void)close(fd);
}

static bool prepare_initial(nx_activation *act, const char *dir, unsigned mode)
{
    nx_unit_diag diag;
    if (write_socket(dir, (mode == 2u || mode == 8u || mode == 9u || mode == 10u ||
                          mode == 11u) ? 1u : 0u) != 0) {
        return false;
    }
    nx_activation_init(act);
    return nx_activation_load_dir(act, dir, &diag) == NX_OK &&
           nx_activation_prepare(act) == NX_OK;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char dir[] = "/tmp/nexora-socket-reload-fuzz-XXXXXX";
    reload_paths p;
    nx_activation act;
    nx_unit_diag diag;
    nx_activation_request req;
    bool ready = false;
    unsigned mode;
    int old_a_fd = -1;
    int old_b_fd = -1;
    uint64_t old_a_gen = 0;
    uint64_t old_b_gen = 0;
    int client = -1;
    size_t base;

    if (size < 1u || mkdtemp(dir) == NULL) return 0;
    base = count_open_fds();
    mode = data[0] % 13u;
    (void)snprintf(p.a, sizeof(p.a), "%s/a.sock", dir);
    (void)snprintf(p.b, sizeof(p.b), "%s/b.sock", dir);
    (void)snprintf(p.blocker, sizeof(p.blocker), "%s/blocker", dir);

    if (!prepare_initial(&act, dir, mode)) {
        nx_activation_close(&act);
        (void)unlink(p.a);
        (void)unlink(p.b);
        remove_file(dir, "app.socket");
        (void)rmdir(dir);
        return 0;
    }
    if (find_socket(&act, p.a) == NULL) __builtin_trap();
    old_a_fd = find_socket(&act, p.a)->fd;
    old_a_gen = find_socket(&act, p.a)->generation;
    if (find_socket(&act, p.b) != NULL) {
        old_b_fd = find_socket(&act, p.b)->fd;
        old_b_gen = find_socket(&act, p.b)->generation;
    }

    if (mode == 5u || mode == 12u) {
        FILE *f = fopen(p.blocker, "w");
        if (f == NULL) __builtin_trap();
        (void)fclose(f);
    }

    switch (mode) {
    case 0: /* no change */
    case 3: /* delivery policy only */
        if (write_socket(dir, mode == 3u ? 3u : 0u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        if (find_socket(&act, p.a)->fd != old_a_fd) __builtin_trap();
        if (find_socket(&act, p.a)->generation != old_a_gen) __builtin_trap();
        require_connect(p.a);
        break;
    case 1: /* add a listener */
        if (write_socket(dir, 1u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        if (find_socket(&act, p.a)->fd != old_a_fd) __builtin_trap();
        if (find_socket(&act, p.b) == NULL) __builtin_trap();
        require_connect(p.a);
        require_connect(p.b);
        break;
    case 2: /* remove a listener */
        if (write_socket(dir, 0u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        if (find_socket(&act, p.b) != NULL) __builtin_trap();
        require_fd_closed(old_b_fd);
        if (access(p.b, F_OK) == 0) __builtin_trap();
        if (find_socket(&act, p.a)->fd != old_a_fd) __builtin_trap();
        require_connect(p.a);
        break;
    case 4: /* duplicate address must be rejected */
    case 6: /* empty ListenStream */
    case 7: /* invalid Accept */
        if (write_socket(dir, mode) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) == NX_OK) __builtin_trap();
        if (find_socket(&act, p.a)->fd != old_a_fd) __builtin_trap();
        require_connect(p.a);
        break;
    case 5: /* bind failure keeps the old listener */
        if (write_socket(dir, 5u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) == NX_OK) __builtin_trap();
        if (find_socket(&act, p.a)->fd != old_a_fd) __builtin_trap();
        require_connect(p.a);
        break;
    case 8: /* remove the first endpoint from a two-endpoint set */
        if (write_socket(dir, 8u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        if (find_socket(&act, p.a) != NULL) __builtin_trap();
        require_fd_closed(old_a_fd);
        if (access(p.a, F_OK) == 0) __builtin_trap();
        if (find_socket(&act, p.b)->fd != old_b_fd) __builtin_trap();
        require_connect(p.b);
        break;
    case 9: /* remove a, then rebuild it while b stays live */
        if (write_socket(dir, 8u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        require_fd_closed(old_a_fd);
        if (access(p.a, F_OK) == 0) __builtin_trap();
        if (find_socket(&act, p.b)->fd != old_b_fd) __builtin_trap();
        if (write_socket(dir, 1u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        if (find_socket(&act, p.a) == NULL) __builtin_trap();
        if (find_socket(&act, p.a)->generation == old_a_gen) __builtin_trap();
        if (find_socket(&act, p.b)->fd != old_b_fd ||
            find_socket(&act, p.b)->generation != old_b_gen) __builtin_trap();
        require_connect(p.a);
        require_connect(p.b);
        break;
    case 10: /* reorder endpoints while keeping both descriptors */
        if (write_socket(dir, 10u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        if (find_socket(&act, p.a)->fd != old_a_fd ||
            find_socket(&act, p.a)->generation != old_a_gen) __builtin_trap();
        if (find_socket(&act, p.b)->fd != old_b_fd ||
            find_socket(&act, p.b)->generation != old_b_gen) __builtin_trap();
        require_connect(p.a);
        require_connect(p.b);
        break;
    case 11: /* reload while an activation request holds duplicated listeners */
        client = connect_unix(p.a);
        if (client < 0) __builtin_trap();
        if (nx_activation_wait(&act, 50, &req, &ready) != NX_OK || !ready) __builtin_trap();
        if (req.fd_count != 2) __builtin_trap();
        if (write_socket(dir, 8u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        if (find_socket(&act, p.a) != NULL) __builtin_trap();
        if (find_socket(&act, p.b)->fd != old_b_fd) __builtin_trap();
        for (size_t i = 0; i < req.fd_count; i++) {
            if (fcntl(req.fds[i], F_GETFD) == -1) __builtin_trap();
        }
        nx_activation_packet_close(&req);
        (void)close(client);
        break;
    case 12: /* failed reload must not poison a later successful reload */
        if (write_socket(dir, 5u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) == NX_OK) __builtin_trap();
        if (find_socket(&act, p.a)->fd != old_a_fd) __builtin_trap();
        (void)unlink(p.blocker);
        if (write_socket(dir, 1u) != 0) __builtin_trap();
        if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
        if (find_socket(&act, p.a)->fd != old_a_fd) __builtin_trap();
        if (find_socket(&act, p.b) == NULL) __builtin_trap();
        require_connect(p.a);
        require_connect(p.b);
        break;
    default: /* repeated add/remove cycles */
        for (unsigned cycle = 0; cycle < 3u; cycle++) {
            uint64_t b_gen;
            int b_fd;
            if (write_socket(dir, 1u) != 0) __builtin_trap();
            if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
            if (find_socket(&act, p.b) == NULL) __builtin_trap();
            b_gen = find_socket(&act, p.b)->generation;
            b_fd = find_socket(&act, p.b)->fd;
            require_connect(p.b);
            if (write_socket(dir, 0u) != 0) __builtin_trap();
            if (nx_activation_reload(&act, dir, &diag) != NX_OK) __builtin_trap();
            if (find_socket(&act, p.b) != NULL) __builtin_trap();
            require_fd_closed(b_fd);
            if (access(p.b, F_OK) == 0) __builtin_trap();
            if (cycle > 0 && b_gen <= old_b_gen) __builtin_trap();
            old_b_gen = b_gen;
            if (find_socket(&act, p.a)->fd != old_a_fd) __builtin_trap();
        }
        break;
    }

    nx_activation_close(&act);
    if (access(p.a, F_OK) == 0 || access(p.b, F_OK) == 0) __builtin_trap();
    if (mode == 5u || mode == 12u) (void)unlink(p.blocker);
    remove_file(dir, "app.socket");
    (void)rmdir(dir);
    if (count_open_fds() != base) __builtin_trap();
    return 0;
}
