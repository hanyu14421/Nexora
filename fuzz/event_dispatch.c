#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "nexora/event/event.h"

#include <errno.h>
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

/* Event dispatch reentry and source lifetime. Modes 0-4 use private socketpairs
 * and assert that freeing self/other, adding a source, reusing an fd number and
 * repeated readiness never deliver a stale callback. Mode 5 combines a real
 * Unix listener with nx-event: the callback closes/rebinds the same path and
 * reattaches, then a second dispatch must reach only the new source. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    int first_count;
    int second_count;
    int new_count;
    nx_event_loop *loop;
    nx_event_source *first;
    nx_event_source *second;
} defer_state;

static int defer_new_cb(nx_event_source *source, void *user)
{
    defer_state *s = user;
    (void)source;
    s->new_count++;
    return NX_EVENT_CONTINUE;
}

static int defer_second_cb(nx_event_source *source, void *user)
{
    defer_state *s = user;
    (void)source;
    s->second_count++;
    return NX_EVENT_CONTINUE;
}

static int defer_first_cb(nx_event_source *source, void *user)
{
    defer_state *s = user;
    s->first_count++;
    nx_event_source_free(source);
    s->first = NULL;
    nx_event_source_free(s->second);
    s->second = NULL;
    s->first = nx_event_add_defer(s->loop, 0, defer_new_cb, s);
    (void)nx_event_trigger(s->first);
    return NX_EVENT_CONTINUE;
}

static int run_defer_mode(void)
{
    nx_event_loop *loop = nx_event_new();
    defer_state s;
    if (loop == NULL) return -1;
    memset(&s, 0, sizeof(s));
    s.loop = loop;
    s.first = nx_event_add_defer(loop, 0, defer_first_cb, &s);
    s.second = nx_event_add_defer(loop, 0, defer_second_cb, &s);
    if (s.first == NULL || s.second == NULL) {
        nx_event_free(loop);
        return -1;
    }
    (void)nx_event_trigger(s.first);
    (void)nx_event_trigger(s.second);
    if (nx_event_run(loop, 0) != 1 || s.first_count != 1 || s.second_count != 0 ||
        s.new_count != 0) {
        nx_event_free(loop);
        return -1;
    }
    if (nx_event_run(loop, 0) != 1 || s.first_count != 1 || s.second_count != 0 ||
        s.new_count != 1) {
        nx_event_free(loop);
        return -1;
    }
    nx_event_free(loop);
    return 0;
}


typedef struct {
    int count;
    int other_count;
    int new_count;
    int fd;
    int peer;
    nx_event_loop *loop;
    nx_event_source *self;
    nx_event_source *other;
    bool free_self;
    bool free_other;
    bool add_new;
    bool reuse_fd;
} event_state;

static int new_cb(nx_event_source *source, int fd, unsigned revents, void *user);

static int io_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    event_state *s = user;
    char c;

    (void)source;
    (void)revents;
    if (read(fd, &c, 1) != 1) return NX_EVENT_CONTINUE;
    s->count++;
    if (s->free_other && s->other != NULL) {
        nx_event_source_free(s->other);
        s->other = NULL;
        s->other_count = -1000; /* any later delivery is a failure */
    }
    if (s->free_self) {
        nx_event_source_free(s->self);
        s->self = NULL;
    }
    if (s->reuse_fd && s->self == NULL) {
        int p[2];
        (void)close(s->fd);
        (void)close(s->peer);
        if (pipe(p) == 0) {
            s->fd = p[0];
            s->peer = p[1];
            s->self = nx_event_add_io(s->loop, s->fd, NX_EVENT_READ, 0, new_cb, s);
        }
    } else if (s->add_new && s->self != NULL) {
        int p[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, p) == 0) {
            s->fd = p[0];
            s->peer = p[1];
            s->self = nx_event_add_io(s->loop, s->fd, NX_EVENT_READ, 0, new_cb, s);
            s->new_count = 0;
        }
    }
    return NX_EVENT_CONTINUE;
}

static int other_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    event_state *s = user;
    char c;
    (void)source;
    (void)revents;
    if (read(fd, &c, 1) == 1 && s->other_count >= 0) s->other_count++;
    return NX_EVENT_CONTINUE;
}

static int new_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    event_state *s = user;
    char c;
    (void)source;
    (void)revents;
    if (read(fd, &c, 1) == 1) s->new_count++;
    return NX_EVENT_CONTINUE;
}

static int write_byte(int fd)
{
    char c = 'x';
    return write(fd, &c, 1) == 1 ? 0 : -1;
}

static int run_mode(unsigned mode)
{
    nx_event_loop *loop = nx_event_new();
    event_state s;
    int a[2] = {-1, -1};
    int b[2] = {-1, -1};
    int rc;

    if (loop == NULL) return -1;
    memset(&s, 0, sizeof(s));
    s.fd = -1;
    s.peer = -1;
    s.loop = loop;
    if (mode <= 4u) {
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, a) != 0) goto fail;
        s.fd = a[0];
        s.peer = a[1];
        s.self = nx_event_add_io(loop, a[0], NX_EVENT_READ, 0, io_cb, &s);
        if (s.self == NULL) goto fail;
        if (mode == 1u) {
            if (socketpair(AF_UNIX, SOCK_STREAM, 0, b) != 0) goto fail;
            s.other = nx_event_add_io(loop, b[0], NX_EVENT_READ, 0, other_cb, &s);
            if (s.other == NULL) goto fail;
            s.free_other = true;
            (void)write_byte(b[1]);
        } else if (mode == 2u) {
            s.add_new = true;
        } else if (mode == 3u) {
            s.free_self = true;
            s.reuse_fd = true;
        }
        (void)write_byte(s.peer);
        rc = nx_event_run(loop, 0);
        if (rc < 0) goto fail;
        if (mode == 0u) {
            if (s.count != 1 || s.self == NULL) goto fail;
            if (nx_event_run(loop, 0) != 0) goto fail;
        } else if (mode == 1u) {
            if (s.count != 1 || s.other_count != -1000) goto fail;
        } else if (mode == 2u) {
            if (s.count != 1 || s.new_count != 0) goto fail;
            (void)write_byte(s.peer);
            if (nx_event_run(loop, 0) != 1 || s.new_count != 1) goto fail;
        } else if (mode == 3u) {
            if (s.count != 1) goto fail;
            if (s.self == NULL) goto fail;
            (void)write_byte(s.peer);
            if (nx_event_run(loop, 0) != 1) goto fail;
            if (s.count != 1 || s.new_count != 1) goto fail;
        } else {
            if (s.count != 1) goto fail;
            (void)write_byte(s.peer);
            if (nx_event_run(loop, 0) != 1 || s.count != 2) goto fail;
        }
        if (s.self != NULL) nx_event_source_free(s.self);
        if (s.other != NULL) nx_event_source_free(s.other);
        /* Modes 2 and 3 replace s.fd/s.peer with a freshly created pair inside
         * the callback. Those descriptors are not owned by the event source
         * (nx_event_add_io never takes ownership), so close them explicitly.
         * Without this, every such iteration leaks two descriptors and long
         * fuzz runs eventually hit EMFILE (errno 24). */
        if (s.fd >= 0 && s.fd != a[0] && s.fd != a[1]) close(s.fd);
        if (s.peer >= 0 && s.peer != a[0] && s.peer != a[1]) close(s.peer);
        close(a[0]); close(a[1]);
        if (b[0] >= 0) { close(b[0]); close(b[1]); }
        nx_event_free(loop);
        return 0;
    }
    nx_event_free(loop);
    return -1;
fail:
    if (s.fd >= 0 && s.fd != a[0] && s.fd != a[1]) close(s.fd);
    if (s.peer >= 0 && s.peer != a[0] && s.peer != a[1]) close(s.peer);
    if (a[0] >= 0) { close(a[0]); close(a[1]); }
    if (b[0] >= 0) { close(b[0]); close(b[1]); }
    nx_event_free(loop);
    return -1;
}

typedef struct {
    nx_activation act;
    nx_event_loop *loop;
    const char *dir;
    char path[420];
    int count;
} socket_event_state;

static void socket_cb(nx_activation_request *req, nx_error error, void *user);

static nx_error rebind_socket(socket_event_state *s)
{
    nx_unit_diag diag;
    nx_activation_close(&s->act);
    nx_activation_init(&s->act);
    if (nx_activation_load_dir(&s->act, s->dir, &diag) != NX_OK) return NX_ERR_PARSE;
    if (nx_activation_prepare(&s->act) != NX_OK) return NX_ERR_IO;
    return nx_activation_attach_event(&s->act, s->loop, socket_cb, s);
}

static void socket_cb(nx_activation_request *req, nx_error error, void *user)
{
    socket_event_state *s = user;
    if (error != NX_OK || req == NULL) {
        s->count = -1000;
        return;
    }
    s->count++;
    nx_activation_packet_close(req);
    if (s->count == 1 && rebind_socket(s) != NX_OK) {
        s->count = -2000;
    }
}

static int unix_connect(const char *path)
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

static int run_socket_mode(void)
{
    char dir[] = "/tmp/nexora-event-dispatch-fuzz-XXXXXX";
    char body[700];
    char unit_path[512];
    nx_unit_diag diag;
    nx_event_loop *loop;
    socket_event_state s;
    FILE *f;
    int c1 = -1;
    int c2 = -1;

    if (mkdtemp(dir) == NULL) return -1;
    memset(&s, 0, sizeof(s));
    (void)snprintf(s.path, sizeof(s.path), "%s/a.sock", dir);
    (void)snprintf(unit_path, sizeof(unit_path), "%s/app.socket", dir);
    (void)snprintf(body, sizeof(body), "[Socket]\nListenStream=%s\nService=app.service\n", s.path);
    f = fopen(unit_path, "w");
    if (f == NULL) return -1;
    if (fputs(body, f) == EOF || fclose(f) != 0) return -1;
    loop = nx_event_new();
    if (loop == NULL) return -1;
    s.loop = loop;
    s.dir = dir;
    nx_activation_init(&s.act);
    if (nx_activation_load_dir(&s.act, dir, &diag) != NX_OK ||
        nx_activation_prepare(&s.act) != NX_OK ||
        nx_activation_attach_event(&s.act, loop, socket_cb, &s) != NX_OK) {
        nx_activation_close(&s.act);
        nx_event_free(loop);
        return -1;
    }
    c1 = unix_connect(s.path);
    if (c1 < 0) goto fail;
    if (nx_event_run(loop, 50) != 1 || s.count != 1) goto fail;
    c2 = unix_connect(s.path);
    if (c2 < 0) goto fail;
    if (nx_event_run(loop, 50) != 1 || s.count != 2) goto fail;
    close(c1); close(c2);
    nx_activation_close(&s.act);
    nx_event_free(loop);
    (void)unlink(unit_path);
    (void)unlink(s.path);
    (void)rmdir(dir);
    return 0;
fail:
    if (c1 >= 0) close(c1);
    if (c2 >= 0) close(c2);
    nx_activation_close(&s.act);
    nx_event_free(loop);
    (void)unlink(unit_path);
    (void)unlink(s.path);
    (void)rmdir(dir);
    return -1;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    unsigned mode;
    if (size < 1u) return 0;
    mode = data[0] % 7u;
    if (mode == 5u) {
        if (run_socket_mode() != 0) __builtin_trap();
        return 0;
    }
    if (mode == 6u) {
        if (run_defer_mode() != 0) __builtin_trap();
        return 0;
    }
    if (run_mode(mode) != 0) __builtin_trap();
    return 0;
}
