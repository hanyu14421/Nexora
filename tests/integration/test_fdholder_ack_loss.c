#define _POSIX_C_SOURCE 200809L

/* A fake holder that receives the ACK, commits, then dies before sending the
 * ACK reply. The client must keep the descriptor it already received instead
 * of closing it and reporting failure. */
#include "fdholder-internal.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { (void)fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static int fake_server(const char *path, int data_fd, int ready_fd)
{
    struct sockaddr_un addr;
    char payload[NX_FDHOLDER_WIRE_PAYLOAD_MAX];
    char reply[8] = {0, 0, 0, 0, 1};
    size_t len = 0;
    size_t nfds = 0;
    int fds[NX_FDHOLDER_WIRE_FDS_MAX];
    int listen_fd;
    int client = -1;
    int one = data_fd;
    int rc = 1;
    size_t i;

    for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
        fds[i] = -1;
    }
    listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd < 0) {
        return 1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    (void)snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listen_fd, 1) != 0) {
        goto out;
    }
    if (write(ready_fd, "r", 1) != 1) {
        goto out;
    }
    client = accept(listen_fd, NULL, NULL);
    if (client < 0 ||
        nx_fdh_frame_recv(client, payload, sizeof(payload), &len, fds, &nfds) != 0 || len == 0) {
        goto out;
    }
    if (nx_fdh_frame_send(client, reply, sizeof(reply), &one, 1) != 0) {
        goto out;
    }
    /* Read the ACK (commit), then exit without sending the confirmation. */
    if (nx_fdh_frame_recv(client, payload, sizeof(payload), &len, fds, &nfds) != 0) {
        goto out;
    }
    rc = 0;
out:
    if (client >= 0) {
        (void)close(client);
    }
    for (i = 0; i < NX_FDHOLDER_WIRE_FDS_MAX; i++) {
        if (fds[i] >= 0) {
            (void)close(fds[i]);
        }
    }
    (void)close(listen_fd);
    _exit(rc);
}

int main(void)
{
    char dir[] = "/tmp/nx-fdh-ackloss-XXXXXX";
    char path[NX_FDHOLDER_PATH_MAX];
    char buf[8];
    int ready[2];
    int data[2];
    int fd = -1;
    pid_t child;
    char byte;
    int status;

    if (mkdtemp(dir) == NULL) {
        return 1;
    }
    (void)snprintf(path, sizeof(path), "%s/holder.sock", dir);
    CHECK(pipe(ready) == 0);
    CHECK(pipe(data) == 0);
    child = fork();
    if (child == 0) {
        int rc;
        (void)alarm(10);
        close(ready[0]);
        close(data[1]);
        rc = fake_server(path, data[0], ready[1]);
        _exit(rc);
    }
    CHECK(child > 0);
    close(ready[1]);
    close(data[0]);
    CHECK(read(ready[0], &byte, 1) == 1);
    close(ready[0]);

    CHECK(nx_fdholder_retrieve(path, "a", true, &fd) == NX_OK);
    CHECK(fd >= 0);
    CHECK(write(data[1], "ping", 4) == 4);
    CHECK(read(fd, buf, 4) == 4);
    CHECK(memcmp(buf, "ping", 4) == 0);
    close(fd);
    close(data[1]);

    CHECK(waitpid(child, &status, 0) == child);
    (void)unlink(path);
    (void)rmdir(dir);
    return 0;
}
