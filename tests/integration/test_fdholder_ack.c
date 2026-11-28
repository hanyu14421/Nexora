#define _POSIX_C_SOURCE 200809L

/* End-to-end consume-with-confirmation: a real holder process serves a client
 * retrieve(), the client receives the descriptor, ACKs, and only then does a
 * second retrieve see ENOENT. */
#include "nexora/activation/fdholder.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { (void)fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static int serve_child(const char *path, int ready_fd)
{
    nx_fdholder holder;
    bool served = false;

    if (nx_fdholder_open(&holder, path) != NX_OK) {
        return 1;
    }
    if (write(ready_fd, "r", 1) != 1) {
        return 1;
    }
    for (;;) {
        if (nx_fdholder_step(&holder, 1000, &served) != NX_OK) {
            continue;
        }
    }
}

int main(void)
{
    char dir[] = "/tmp/nx-fdholder-ack-XXXXXX";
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
    child = fork();
    if (child == 0) {
        int rc;
        (void)alarm(15);
        close(ready[0]);
        rc = serve_child(path, ready[1]);
        _exit(rc);
    }
    CHECK(child > 0);
    close(ready[1]);
    CHECK(read(ready[0], &byte, 1) == 1);
    close(ready[0]);

    CHECK(pipe(data) == 0);
    CHECK(nx_fdholder_store(path, "a", data[0], 0) == NX_OK);
    close(data[0]);

    /* consume=true now requires the holder's token and sends an ACK back. */
    CHECK(nx_fdholder_retrieve(path, "a", true, &fd) == NX_OK);
    CHECK(fd >= 0);
    CHECK(write(data[1], "ping", 4) == 4);
    CHECK(read(fd, buf, 4) == 4);
    CHECK(memcmp(buf, "ping", 4) == 0);
    close(fd);
    close(data[1]);

    /* Committed: the entry is gone, and a second consume cannot replay it. */
    {
        int again = -1;
        nx_error err = nx_fdholder_retrieve(path, "a", true, &again);
        CHECK(err == NX_ERR_NOT_FOUND);
        CHECK(again == -1);
    }

    CHECK(kill(child, SIGTERM) == 0);
    CHECK(waitpid(child, &status, 0) == child);
    (void)unlink(path);
    (void)rmdir(dir);
    return 0;
}
