#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/fdholder.h"
#include "nexora/activation/socket.h"

#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CHECK(cond) do { if (!(cond)) { (void)fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); return 1; } } while (0)

static int serve_child(const char *path, int ready_fd)
{
    nx_fdholder holder;
    nx_error err = nx_fdholder_open(&holder, path);
    bool served;
    if (err != NX_OK) {
        return 1;
    }
    if (write(ready_fd, "r", 1) != 1) {
        return 1;
    }
    while (nx_fdholder_step(&holder, 500, &served) == NX_OK) {
        /* runs until the parent kills the process */
    }
    nx_fdholder_close(&holder);
    return 0;
}

int main(void)
{
    char dir[] = "/tmp/nx-fdholder-XXXXXX";
    char path[NX_FDHOLDER_PATH_MAX];
    char ids[4][NX_FDHOLDER_ID_MAX];
    size_t count = 0;
    int ready[2];
    int sv[2];
    int retrieved = -1;
    pid_t child;
    char byte;

    if (mkdtemp(dir) == NULL) {
        return 1;
    }
    (void)snprintf(path, sizeof(path), "%s/holder.sock", dir);
    CHECK(pipe(ready) == 0);
    child = fork();
    if (child == 0) {
        int rc;
        (void)alarm(10);
        close(ready[0]);
        rc = serve_child(path, ready[1]);
        _exit(rc);
    }
    CHECK(child > 0);
    close(ready[1]);
    CHECK(read(ready[0], &byte, 1) == 1);
    close(ready[0]);

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(nx_fdholder_store(path, "main", sv[0], 0) == NX_OK);
    close(sv[0]);
    CHECK(nx_fdholder_list(path, ids, 4, &count) == NX_OK);
    CHECK(count == 1 && strcmp(ids[0], "main") == 0);
    CHECK(nx_fdholder_retrieve(path, "main", false, &retrieved) == NX_OK);
    CHECK(retrieved >= 0);
    CHECK(write(sv[1], "ping", 4) == 4);
    {
        char buf[8];
        CHECK(read(retrieved, buf, sizeof(buf)) == 4);
        CHECK(memcmp(buf, "ping", 4) == 0);
    }
    close(retrieved);
    CHECK(nx_fdholder_delete(path, "main") == NX_OK);
    CHECK(nx_fdholder_list(path, ids, 4, &count) == NX_OK);
    CHECK(count == 0);

    CHECK(nx_fdholder_store(path, "short", sv[1], 5) == NX_OK);
    {
        struct timespec ts = {0, 20 * 1000 * 1000};
        (void)nanosleep(&ts, NULL);
    }
    CHECK(nx_fdholder_list(path, ids, 4, &count) == NX_OK);
    CHECK(count == 0);

    /* A client that connects and never writes must not block the next
     * request indefinitely. */
    {
        int slow = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un addr;
        struct timespec start;
        struct timespec end;
        long elapsed_ms;
        CHECK(slow >= 0);
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        CHECK(strlen(path) < sizeof(addr.sun_path));
        (void)memcpy(addr.sun_path, path, strlen(path) + 1);
        CHECK(connect(slow, (struct sockaddr *)&addr, sizeof(addr)) == 0);
        (void)clock_gettime(CLOCK_MONOTONIC, &start);
        (void)alarm(6);
        CHECK(nx_fdholder_list(path, ids, 4, &count) == NX_OK);
        (void)alarm(0);
        (void)clock_gettime(CLOCK_MONOTONIC, &end);
        elapsed_ms = (long)(end.tv_sec - start.tv_sec) * 1000 +
                     (end.tv_nsec - start.tv_nsec) / 1000000;
        CHECK(elapsed_ms < 2500);
        CHECK(count == 0);
        close(slow);
    }

    /* A trickle client sending one byte below the old idle timeout must
     * still be cut off by the absolute frame deadline. */
    {
        int slow = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un addr;
        struct timespec start;
        struct timespec end;
        long elapsed_ms;
        pid_t trickler;
        CHECK(slow >= 0);
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        CHECK(strlen(path) < sizeof(addr.sun_path));
        (void)memcpy(addr.sun_path, path, strlen(path) + 1);
        CHECK(connect(slow, (struct sockaddr *)&addr, sizeof(addr)) == 0);
        trickler = fork();
        if (trickler == 0) {
            char c = 'L';
            int i;
            for (i = 0; i < 20; i++) {
                struct timespec ts = {0, 500 * 1000 * 1000};
                if (write(slow, &c, 1) < 0) {
                    break;
                }
                (void)nanosleep(&ts, NULL);
            }
            _exit(0);
        }
        CHECK(trickler > 0);
        close(slow);
        (void)clock_gettime(CLOCK_MONOTONIC, &start);
        (void)alarm(7);
        CHECK(nx_fdholder_list(path, ids, 4, &count) == NX_OK);
        (void)alarm(0);
        (void)clock_gettime(CLOCK_MONOTONIC, &end);
        elapsed_ms = (long)(end.tv_sec - start.tv_sec) * 1000 +
                     (end.tv_nsec - start.tv_nsec) / 1000000;
        CHECK(elapsed_ms < 4000);
        (void)kill(trickler, SIGKILL);
        (void)waitpid(trickler, NULL, 0);
    }

    /* A live daemon at the same path must not be unlinked or replaced. */
    {
        nx_fdholder second;
        CHECK(nx_fdholder_open(&second, path) == NX_ERR_CONFLICT);
        CHECK(nx_fdholder_list(path, ids, 4, &count) == NX_OK);
    }

#ifdef NX_FDHOLDER_CLI
    {
        char early[NX_FDHOLDER_PATH_MAX];
        char cli[512];
        char cmd[2048];
        int early_fd = -1;
        int client;
        int accepted;
        int status = 0;
        (void)snprintf(early, sizeof(early), "%s/early.sock", dir);
        if (access(NX_FDHOLDER_CLI, X_OK) == 0) {
            (void)snprintf(cli, sizeof(cli), "%s", NX_FDHOLDER_CLI);
        } else {
            (void)snprintf(cli, sizeof(cli), "build/nx-fdholder");
        }
        (void)snprintf(cmd, sizeof(cmd), "%s bind %s early unix:%s", cli, path, early);
        CHECK(system(cmd) == 0);
        CHECK(nx_fdholder_retrieve(path, "early", false, &early_fd) == NX_OK);
        CHECK((client = socket(AF_UNIX, SOCK_STREAM, 0)) >= 0);
        {
            struct sockaddr_un un;
            memset(&un, 0, sizeof(un));
            un.sun_family = AF_UNIX;
            (void)snprintf(un.sun_path, sizeof(un.sun_path), "%.107s", early);
            CHECK(connect(client, (struct sockaddr *)&un, sizeof(un)) == 0);
        }
        CHECK((accepted = accept(early_fd, NULL, NULL)) >= 0);
        CHECK(write(client, "early", 5) == 5);
        {
            char buf[8];
            CHECK(read(accepted, buf, sizeof(buf)) == 5);
            CHECK(memcmp(buf, "early", 5) == 0);
        }
        close(accepted);
        close(client);
        close(early_fd);
        {
            char act_dir[300];
            char file[400];
            nx_unit_diag diag;
            nx_activation act;
            FILE *f;
            (void)snprintf(act_dir, sizeof(act_dir), "%s/units", dir);
            (void)mkdir(act_dir, 0700);
            (void)snprintf(file, sizeof(file), "%s/early.socket", act_dir);
            f = fopen(file, "w");
            CHECK(f != NULL);
            (void)fprintf(f, "[Socket]\nListenStream=127.0.0.1:0\nFdHolder=%s\n"
                           "FdHolderId=early\nService=echo\n", path);
            (void)fclose(f);
            nx_activation_init(&act);
            if (nx_activation_load_dir(&act, act_dir, &diag) != NX_OK) {
                (void)fprintf(stderr, "diag: %s\n", nx_unit_diag_message(&diag));
                return 1;
            }
            CHECK(nx_activation_prepare(&act) == NX_OK);
            CHECK(act.socket_count == 2);
            CHECK(act.sockets[0].source == NX_SOCKET_SOURCE_BIND);
            CHECK(act.sockets[1].source == NX_SOCKET_SOURCE_FDHOLDER);
            CHECK(nx_activation_find(&act, "early") != NULL);
            {
                struct sockaddr_in sin;
                nx_activation_request req;
                bool packet_ready = false;
                unsigned port = nx_activation_bound_port(&act, "early");
                int tcp = socket(AF_INET, SOCK_STREAM, 0);
                CHECK(tcp >= 0);
                memset(&sin, 0, sizeof(sin));
                sin.sin_family = AF_INET;
                sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                sin.sin_port = htons((uint16_t)port);
                CHECK(port != 0);
                CHECK(connect(tcp, (struct sockaddr *)&sin, sizeof(sin)) == 0);
                CHECK(nx_activation_wait(&act, 5000, &req, &packet_ready) == NX_OK);
                CHECK(packet_ready);
                CHECK(req.fd_count == 2);
                CHECK(strcmp(req.names[0], "early") == 0);
                nx_activation_packet_close(&req);
                close(tcp);
            }
            nx_activation_close(&act);
        }
        (void)unlink(early);
        (void)status;
    }
#endif

    close(sv[1]);
    (void)kill(child, SIGTERM);
    (void)waitpid(child, NULL, 0);
    (void)unlink(path);
    (void)rmdir(dir);
    (void)printf("fdholder checks passed\n");
    return 0;
}
