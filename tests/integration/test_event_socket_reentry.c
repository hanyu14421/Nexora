#define _POSIX_C_SOURCE 200809L

#include "../harness.h"
#include "nexora/activation/socket.h"
#include "nexora/event/event.h"
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

typedef struct {
    nx_activation act;
    nx_event_loop *loop;
    const char *dir;
    char path[420];
    int calls;
} reentry_state;

static void socket_cb(nx_activation_request *req, nx_error error, void *user);

static int rebind(reentry_state *s)
{
    nx_unit_diag diag;
    NX_REQUIRE(nx_activation_close(&s->act) == NX_OK);
    nx_activation_init(&s->act);
    NX_REQUIRE(nx_activation_load_dir(&s->act, s->dir, &diag) == NX_OK);
    NX_REQUIRE(nx_activation_prepare(&s->act) == NX_OK);
    NX_REQUIRE(nx_activation_attach_event(&s->act, s->loop, socket_cb, s) == NX_OK);
    return 0;
}

static void socket_cb(nx_activation_request *req, nx_error error, void *user)
{
    reentry_state *s = user;
    if (error != NX_OK || req == NULL) {
        s->calls = -1000;
        return;
    }
    s->calls++;
    nx_activation_packet_close(req);
    if (s->calls == 1) {
        (void)rebind(s);
    }
}

static int connect_path(const char *path)
{
    struct sockaddr_un sa;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    (void)snprintf(sa.sun_path, sizeof(sa.sun_path), "%.107s", path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void nx_test_close_and_rebind_in_callback(void)
{
    char dir[] = "/tmp/nexora-event-socket-reentry-XXXXXX";
    char unit_path[460];
    char body[640];
    nx_unit_diag diag;
    reentry_state s;
    FILE *f;
    int c1, c2;

    NX_REQUIRE(mkdtemp(dir) != NULL);
    memset(&s, 0, sizeof(s));
    (void)snprintf(s.path, sizeof(s.path), "%s/a.sock", dir);
    s.dir = dir;
    s.loop = nx_event_new();
    NX_REQUIRE(s.loop != NULL);
    (void)snprintf(unit_path, sizeof(unit_path), "%s/app.socket", dir);
    (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nService=app.service\n", s.path);
    f = fopen(unit_path, "w");
    NX_REQUIRE(f != NULL);
    NX_REQUIRE(fputs(body, f) != EOF);
    NX_REQUIRE(fclose(f) == 0);

    nx_activation_init(&s.act);
    NX_REQUIRE(nx_activation_load_dir(&s.act, dir, &diag) == NX_OK);
    NX_REQUIRE(nx_activation_prepare(&s.act) == NX_OK);
    NX_REQUIRE(nx_activation_attach_event(&s.act, s.loop, socket_cb, &s) == NX_OK);

    c1 = connect_path(s.path);
    NX_REQUIRE(c1 >= 0);
    NX_CHECK_INT(nx_event_run(s.loop, 50), 1);
    NX_CHECK_INT(s.calls, 1);

    c2 = connect_path(s.path);
    NX_REQUIRE(c2 >= 0);
    NX_CHECK_INT(nx_event_run(s.loop, 50), 1);
    NX_CHECK_INT(s.calls, 2);

    close(c1);
    close(c2);
    NX_REQUIRE(nx_activation_close(&s.act) == NX_OK);
    nx_event_free(s.loop);
    (void)unlink(s.path);
    (void)rmdir(dir);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_close_and_rebind_in_callback);
    NX_TEST_END();
}
