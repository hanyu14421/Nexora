#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/fdholder.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { (void)fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static pid_t serve_child(const char *path, const char *rules, const char *ready)
{
    pid_t child = fork();
    if (child == 0) {
        nx_fdholder holder;
        nx_error err;
        bool served;
        int fd;
        (void)alarm(15);
        err = nx_fdholder_open_rules(&holder, path, rules);
        if (err != NX_OK) {
            _exit(1);
        }
        fd = open(ready, O_WRONLY | O_CREAT, 0600);
        if (fd >= 0) {
            if (write(fd, "r", 1) != 1) {
                _exit(1);
            }
            (void)close(fd);
        }
        while (nx_fdholder_step(&holder, 400, &served) == NX_OK) {
            /* parent kills us */
        }
        nx_fdholder_close(&holder);
        _exit(0);
    }
    return child;
}

static int wait_ready(const char *ready)
{
    int i;
    for (i = 0; i < 100; i++) {
        if (access(ready, F_OK) == 0) {
            return 0;
        }
        {
            struct timespec ts = {0, 20 * 1000 * 1000};
            (void)nanosleep(&ts, NULL);
        }
    }
    return -1;
}

int main(void)
{
    char dir[] = "/tmp/nx-fdh-dump-XXXXXX";
    char a[300];
    char b[300];
    char ready_a[300];
    char ready_b[300];
    char ids[8][NX_FDHOLDER_ID_MAX];
    int fds[8];
    size_t count = 0;
    pid_t ca;
    pid_t cb;
    int sa[2];
    int sb[2];
    int sc[2];
    int sd[2];
    const char *names[2] = {"alpha", "beta"};
    int src_fds[2];
    const char *replace[1] = {"alpha"};
    int repl_fd[1];

    if (mkdtemp(dir) == NULL) {
        return 1;
    }
    (void)snprintf(a, sizeof(a), "%s/a.sock", dir);
    (void)snprintf(b, sizeof(b), "%s/b.sock", dir);
    (void)snprintf(ready_a, sizeof(ready_a), "%s/a.ready", dir);
    (void)snprintf(ready_b, sizeof(ready_b), "%s/b.ready", dir);
    ca = serve_child(a, NULL, ready_a);
    cb = serve_child(b, NULL, ready_b);
    CHECK(ca > 0 && cb > 0);
    CHECK(wait_ready(ready_a) == 0 && wait_ready(ready_b) == 0);

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sa) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sb) == 0);
    src_fds[0] = sa[0];
    src_fds[1] = sb[0];
    CHECK(nx_fdholder_store_many(a, names, src_fds, 2, 0) == NX_OK);
    close(sa[0]);
    close(sb[0]);

    CHECK(nx_fdholder_getdump(a, ids, fds, 8, &count) == NX_OK);
    CHECK(count == 2);
    CHECK((strcmp(ids[0], "alpha") == 0 && strcmp(ids[1], "beta") == 0) ||
          (strcmp(ids[0], "beta") == 0 && strcmp(ids[1], "alpha") == 0));
    close(fds[0]);
    close(fds[1]);

    /* Move the whole state to the second daemon. */
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sc) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sd) == 0);
    {
        int dump_fds[2] = {sc[0], sd[0]};
        const char *dump_ids[2] = {"alpha", "beta"};
        CHECK(nx_fdholder_setdump(b, dump_ids, dump_fds, 2) == NX_OK);
    }
    close(sc[0]);
    close(sd[0]);
    CHECK(nx_fdholder_getdump(b, ids, fds, 8, &count) == NX_OK);
    CHECK(count == 2);
    close(fds[0]);
    close(fds[1]);

    /* Collision replaces the old descriptor rather than returning EBUSY. */
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sc) == 0);
    repl_fd[0] = sc[0];
    CHECK(nx_fdholder_setdump(b, replace, repl_fd, 1) == NX_OK);
    close(sc[0]);
    CHECK(nx_fdholder_getdump(b, ids, fds, 8, &count) == NX_OK);
    CHECK(count == 2);
    close(fds[0]);
    close(fds[1]);

    /* A full table must still accept SetDump entries whose IDs already exist:
     * they replace slots instead of consuming free ones. */
    {
        char fill_ids[NX_FDHOLDER_MAX][NX_FDHOLDER_ID_MAX];
        const char *fill_names[NX_FDHOLDER_MAX];
        int fill_fds[NX_FDHOLDER_MAX];
        size_t i;

        for (i = 0; i < NX_FDHOLDER_MAX - 2; i++) {
            int pair[2];
            (void)snprintf(fill_ids[i], sizeof(fill_ids[i]), "fill%zu", i);
            CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
            fill_names[i] = fill_ids[i];
            fill_fds[i] = pair[0];
            CHECK(nx_fdholder_store_many(b, &fill_names[i], &fill_fds[i], 1, 0) == NX_OK);
            close(pair[0]);
            close(pair[1]);
        }
        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sc) == 0);
        repl_fd[0] = sc[0];
        CHECK(nx_fdholder_setdump(b, replace, repl_fd, 1) == NX_OK);
        close(sc[0]);
        close(sc[1]);
    }

    CHECK(nx_fdholder_delete(b, "alpha") == NX_OK);
    CHECK(nx_fdholder_delete(b, "beta") == NX_OK);

    close(sa[1]);
    close(sb[1]);
    close(sc[1]);
    close(sd[1]);
    (void)kill(ca, SIGTERM);
    (void)kill(cb, SIGTERM);
    (void)waitpid(ca, NULL, 0);
    (void)waitpid(cb, NULL, 0);
    (void)unlink(a);
    (void)unlink(b);
    (void)unlink(ready_a);
    (void)unlink(ready_b);
    (void)rmdir(dir);
    (void)printf("fdholder dump checks passed\n");
    return 0;
}
