#define _POSIX_C_SOURCE 200809L

#include "nexora/event/event.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Timer lifecycle inside the real event loop. The target uses short 1-2 ms
 * timers and 10 ms waits so the expiration is observable, then exercises
 * one-shot removal, periodic coalescing, re-arm-before-dispatch, freeing a
 * ready timer from another callback, timer/IO/defer/quit interleaving and
 * timerfd cleanup. No source slot is written directly. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    nx_event_loop *loop;
    nx_event_source *a;
    nx_event_source *b;
    nx_event_source *io;
    nx_event_source *defer;
    int a_hits;
    int b_hits;
    int new_hits;
    int defer_hits;
    int io_hits;
    int action;
    int fd[2];
} timer_state;

static int timer_new_cb(nx_event_source *source, void *user);

static int io_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    timer_state *s = user;
    char c;
    (void)source;
    (void)revents;
    if (read(fd, &c, 1) == 1) s->io_hits++;
    if (s->action == 1) {
        (void)nx_event_set_timer(s->a, 100, 0);
        nx_event_source_free(s->a);
        s->a = nx_event_add_timer(s->loop, 2, 0, 0, timer_new_cb, s);
    } else if (s->action == 2) {
        nx_event_source_free(s->a);
        s->a = NULL;
    }
    return NX_EVENT_CONTINUE;
}

static int timer_a_cb(nx_event_source *source, void *user)
{
    timer_state *s = user;
    (void)source;
    s->a_hits++;
    return NX_EVENT_CONTINUE;
}

static int timer_b_cb(nx_event_source *source, void *user)
{
    timer_state *s = user;
    (void)source;
    s->b_hits++;
    return NX_EVENT_CONTINUE;
}

static int timer_new_cb(nx_event_source *source, void *user)
{
    timer_state *s = user;
    (void)source;
    s->new_hits++;
    return NX_EVENT_CONTINUE;
}

static int defer_cb(nx_event_source *source, void *user)
{
    timer_state *s = user;
    (void)source;
    s->defer_hits++;
    return NX_EVENT_CONTINUE;
}

static void sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

/* nx_event_run() follows POSIX wait semantics: a signal can interrupt the
 * wait and yield 0. Fuzz harnesses that require "the timer must have fired"
 * should retry that transient result instead of treating it as a missing
 * event. A genuine empty poll (errno not EINTR) still returns 0. */
static int run_event(nx_event_loop *loop, int timeout_ms)
{
    int rc = 0;
    int tries;

    for (tries = 0; tries < 3; tries++) {
        errno = 0;
        rc = nx_event_run(loop, timeout_ms);
        if (rc != 0 || errno != EINTR) return rc;
    }
    return rc;
}

static int fd_count(void)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    int n = 0;
    if (d == NULL) return -1;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0) n++;
    }
    closedir(d);
    return n;
}

static int run_one_shot(void)
{
    nx_event_loop *loop = nx_event_new();
    timer_state s;
    int rc;
    if (loop == NULL) return -1;
    memset(&s, 0, sizeof(s));
    s.loop = loop;
    s.a = nx_event_add_timer(loop, 2, 0, 0, timer_a_cb, &s);
    if (s.a == NULL) { nx_event_free(loop); return -1; }
    rc = run_event(loop, 100);
    if (rc != 1 || s.a_hits != 1) { nx_event_free(loop); return -1; }
    if (nx_event_has_waitable_sources(loop)) { nx_event_free(loop); return -1; }
    if (run_event(loop, 0) != 0) { nx_event_free(loop); return -1; }
    nx_event_source_free(s.a);
    nx_event_free(loop);
    return 0;
}

static int run_periodic_coalescing(void)
{
    nx_event_loop *loop = nx_event_new();
    timer_state s;
    int rc1, rc2;
    if (loop == NULL) return -1;
    memset(&s, 0, sizeof(s));
    s.loop = loop;
    s.a = nx_event_add_timer(loop, 1, 1, 0, timer_a_cb, &s);
    if (s.a == NULL) { nx_event_free(loop); return -1; }
    rc1 = run_event(loop, 100);
    rc2 = run_event(loop, 0);
    /* The kernel may have accumulated many expirations; a ready record yields
     * one callback per run, never the raw expiration count. Capture the hit
     * count after the first run: the second run may legitimately add one more
     * callback, so checking the final count against 1 would reject valid
     * coalescing. */
    if (rc1 != 1 || s.a_hits < 1 || s.a_hits > 2 || rc2 < 0 || rc2 > 1 ||
        s.a_hits > rc1 + rc2) {
        nx_event_free(loop);
        return -1;
    }
    (void)nx_event_disable(s.a);
    nx_event_source_free(s.a);
    nx_event_free(loop);
    return 0;
}

static int run_rearm_and_fd_reuse(void)
{
    nx_event_loop *loop = nx_event_new();
    timer_state s;
    int rc;
    int p[2];
    if (loop == NULL) return -1;
    memset(&s, 0, sizeof(s));
    s.loop = loop;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, p) != 0) { nx_event_free(loop); return -1; }
    s.fd[0] = p[0]; s.fd[1] = p[1];
    s.a = nx_event_add_timer(loop, 2, 0, 0, timer_a_cb, &s);
    s.io = nx_event_add_io(loop, p[0], NX_EVENT_READ, NX_EVENT_PRIORITY_MIN, io_cb, &s);
    if (s.a == NULL || s.io == NULL) { nx_event_free(loop); close(p[0]); close(p[1]); return -1; }
    s.action = 1;
    sleep_ms(10);
    if (write(p[1], "x", 1) != 1) { nx_event_free(loop); close(p[0]); close(p[1]); return -1; }
    rc = run_event(loop, 0);
    if (rc != 1 || s.io_hits != 1 || s.a_hits != 0) {
        nx_event_free(loop); close(p[0]); close(p[1]); return -1;
    }
    /* The IO callback at the lowest priority has already re-armed then freed
     * the timer whose old ready record is still in this batch. The replacement
     * must not consume the stale expiration and must not run the old callback. */
    if (run_event(loop, 0) != 0 || s.new_hits != 0 || s.a_hits != 0) {
        nx_event_free(loop); close(p[0]); close(p[1]); return -1;
    }
    sleep_ms(10);
    rc = run_event(loop, 100);
    if (rc != 1 || s.new_hits != 1 || s.a_hits != 0) {
        nx_event_free(loop); close(p[0]); close(p[1]); return -1;
    }
    nx_event_source_free(s.a);
    nx_event_source_free(s.io);
    nx_event_free(loop);
    close(p[0]); close(p[1]);
    return 0;
}

static int run_free_ready_timer(void)
{
    nx_event_loop *loop = nx_event_new();
    timer_state s;
    int p[2];
    if (loop == NULL) return -1;
    memset(&s, 0, sizeof(s));
    s.loop = loop;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, p) != 0) { nx_event_free(loop); return -1; }
    s.fd[0] = p[0]; s.fd[1] = p[1];
    s.a = nx_event_add_timer(loop, 2, 0, 0, timer_a_cb, &s);
    s.io = nx_event_add_io(loop, p[0], NX_EVENT_READ, NX_EVENT_PRIORITY_MIN, io_cb, &s);
    if (s.a == NULL || s.io == NULL) { nx_event_free(loop); close(p[0]); close(p[1]); return -1; }
    s.action = 2;
    sleep_ms(10);
    if (write(p[1], "x", 1) != 1) { nx_event_free(loop); close(p[0]); close(p[1]); return -1; }
    /* IO callback frees the timer that is also ready; the timer callback must
     * never run. */
    if (run_event(loop, 0) != 1 || s.io_hits != 1 || s.a_hits != 0) {
        nx_event_free(loop); close(p[0]); close(p[1]); return -1;
    }
    nx_event_source_free(s.a);
    nx_event_source_free(s.io);
    nx_event_free(loop);
    close(p[0]); close(p[1]);
    return 0;
}

static int run_quit_with_ready(void)
{
    nx_event_loop *loop = nx_event_new();
    timer_state s;
    if (loop == NULL) return -1;
    memset(&s, 0, sizeof(s));
    s.loop = loop;
    s.a = nx_event_add_timer(loop, 1, 0, -1, timer_a_cb, &s);
    s.b = nx_event_add_timer(loop, 1, 0, 0, timer_b_cb, &s);
    s.defer = nx_event_add_defer(loop, 0, defer_cb, &s);
    if (s.a == NULL || s.b == NULL || s.defer == NULL) { nx_event_free(loop); return -1; }
    (void)nx_event_trigger(s.defer);
    sleep_ms(3);
    /* quit is set by the first timer; the already-ready second timer and defer
     * still run in this dispatch. nx_event_loop_run() observes quit after this
     * call and stops before another wait. */
    if (run_event(loop, 50) != 3 || s.a_hits != 1 || s.b_hits != 1 ||
        s.defer_hits != 1) {
        nx_event_free(loop);
        return -1;
    }
    nx_event_source_free(s.a);
    nx_event_source_free(s.b);
    nx_event_source_free(s.defer);
    nx_event_free(loop);
    return 0;
}

static int run_fd_baseline(void)
{
    nx_event_loop *loop = nx_event_new();
    int before;
    int i;
    if (loop == NULL) return -1;
    before = fd_count();
    if (before < 0) { nx_event_free(loop); return -1; }
    for (i = 0; i < 64; i++) {
        nx_event_source *t = nx_event_add_timer(loop, 1, 0, 0, timer_a_cb, NULL);
        if (t == NULL) { nx_event_free(loop); return -1; }
        nx_event_source_free(t);
    }
    if (fd_count() != before) { nx_event_free(loop); return -1; }
    nx_event_free(loop);
    return 0;
}

static int run_mode(unsigned mode)
{
    switch (mode) {
    case 0: return run_one_shot();
    case 1: return run_periodic_coalescing();
    case 2: return run_rearm_and_fd_reuse();
    case 3: return run_free_ready_timer();
    case 4: return run_quit_with_ready();
    case 5: return run_fd_baseline();
    default: return -1;
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    unsigned mode;
    if (size < 1u) return 0;
    mode = data[0] % 6u;
    if (run_mode(mode) != 0) __builtin_trap();
    return 0;
}
