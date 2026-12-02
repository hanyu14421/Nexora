#define _POSIX_C_SOURCE 200809L

#include "../harness.h"
#include "nexora/event/event.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    nx_event_loop *loop;
    nx_event_source *timer;
    nx_event_source *other;
    nx_event_source *defer;
    int old_hits;
    int new_hits;
    int other_hits;
    int defer_hits;
    int io_hits;
    int action;
    int fd[2];
} timer_probe;

static int new_timer_cb(nx_event_source *source, void *user);
static int old_timer_cb(nx_event_source *source, void *user)
{
    timer_probe *p = user;
    (void)source;
    p->old_hits++;
    return NX_EVENT_CONTINUE;
}

static int other_timer_cb(nx_event_source *source, void *user)
{
    timer_probe *p = user;
    (void)source;
    p->other_hits++;
    return NX_EVENT_CONTINUE;
}

static int new_timer_cb(nx_event_source *source, void *user)
{
    timer_probe *p = user;
    (void)source;
    p->new_hits++;
    return NX_EVENT_CONTINUE;
}

static int defer_cb(nx_event_source *source, void *user)
{
    timer_probe *p = user;
    (void)source;
    p->defer_hits++;
    return NX_EVENT_CONTINUE;
}

static int io_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    timer_probe *p = user;
    char c;
    (void)source;
    (void)revents;
    if (read(fd, &c, 1) == 1) p->io_hits++;
    if (p->action == 1) {
        (void)nx_event_set_timer(p->timer, 100, 0);
        nx_event_source_free(p->timer);
        p->timer = nx_event_add_timer(p->loop, 2, 0, 0, new_timer_cb, p);
    } else if (p->action == 2) {
        nx_event_source_free(p->timer);
        p->timer = NULL;
    }
    return NX_EVENT_CONTINUE;
}

static void sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)((ms % 1000u) * 1000000u);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

static void prepare_pipe(timer_probe *p)
{
    NX_REQUIRE(socketpair(AF_UNIX, SOCK_STREAM, 0, p->fd) == 0);
}

static void nx_test_rearm_replaces_ready_timer(void)
{
    timer_probe p;
    memset(&p, 0, sizeof(p));
    p.loop = nx_event_new();
    NX_REQUIRE(p.loop != NULL);
    prepare_pipe(&p);
    p.timer = nx_event_add_timer(p.loop, 2, 0, 0, old_timer_cb, &p);
    NX_REQUIRE(p.timer != NULL);
    p.other = nx_event_add_io(p.loop, p.fd[0], NX_EVENT_READ, NX_EVENT_PRIORITY_MIN,
                              io_cb, &p);
    NX_REQUIRE(p.other != NULL);
    p.action = 1;
    sleep_ms(10);
    NX_REQUIRE(write(p.fd[1], "x", 1) == 1);

    NX_CHECK_INT(nx_event_run(p.loop, 0), 1);
    NX_CHECK_INT(p.io_hits, 1);
    NX_CHECK_INT(p.old_hits, 0);
    NX_CHECK_INT(p.new_hits, 0);
    NX_REQUIRE(p.timer != NULL);

    NX_CHECK_INT(nx_event_run(p.loop, 0), 0);
    sleep_ms(10);
    NX_CHECK_INT(nx_event_run(p.loop, 100), 1);
    NX_CHECK_INT(p.new_hits, 1);
    NX_CHECK_INT(p.old_hits, 0);

    nx_event_source_free(p.timer);
    nx_event_source_free(p.other);
    nx_event_free(p.loop);
    close(p.fd[0]);
    close(p.fd[1]);
}

static void nx_test_io_frees_ready_timer(void)
{
    timer_probe p;
    memset(&p, 0, sizeof(p));
    p.loop = nx_event_new();
    NX_REQUIRE(p.loop != NULL);
    prepare_pipe(&p);
    p.timer = nx_event_add_timer(p.loop, 2, 0, 0, old_timer_cb, &p);
    NX_REQUIRE(p.timer != NULL);
    p.other = nx_event_add_io(p.loop, p.fd[0], NX_EVENT_READ, NX_EVENT_PRIORITY_MIN,
                              io_cb, &p);
    NX_REQUIRE(p.other != NULL);
    p.action = 2;
    sleep_ms(10);
    NX_REQUIRE(write(p.fd[1], "x", 1) == 1);

    NX_CHECK_INT(nx_event_run(p.loop, 0), 1);
    NX_CHECK_INT(p.io_hits, 1);
    NX_CHECK_INT(p.old_hits, 0);

    nx_event_source_free(p.other);
    nx_event_free(p.loop);
    close(p.fd[0]);
    close(p.fd[1]);
}

static int quit_timer_cb(nx_event_source *source, void *user)
{
    timer_probe *p = user;
    (void)source;
    p->old_hits++;
    (void)nx_event_trigger(p->defer);
    nx_event_quit(p->loop);
    return NX_EVENT_CONTINUE;
}

static void nx_test_quit_keeps_ready_batch(void)
{
    timer_probe p;
    memset(&p, 0, sizeof(p));
    p.loop = nx_event_new();
    NX_REQUIRE(p.loop != NULL);
    p.timer = nx_event_add_timer(p.loop, 1, 0, -1, quit_timer_cb, &p);
    p.other = nx_event_add_timer(p.loop, 1, 0, 0, other_timer_cb, &p);
    p.defer = nx_event_add_defer(p.loop, 0, defer_cb, &p);
    NX_REQUIRE(p.timer != NULL);
    NX_REQUIRE(p.other != NULL);
    NX_REQUIRE(p.defer != NULL);
    sleep_ms(3);

    NX_CHECK_INT(nx_event_run(p.loop, 50), 3);
    NX_CHECK_INT(p.old_hits, 1);
    NX_CHECK_INT(p.other_hits, 1);
    NX_CHECK_INT(p.defer_hits, 1);

    nx_event_source_free(p.timer);
    nx_event_source_free(p.other);
    nx_event_source_free(p.defer);
    nx_event_free(p.loop);
}


static int post_quit_io_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    (void)source;
    (void)fd;
    (void)revents;
    (*(int *)user)++;
    return NX_EVENT_CONTINUE;
}

static void nx_test_run_after_quit_is_terminal(void)
{
    timer_probe p;
    nx_event_source *late;
    int pipefd[2];
    int late_hits = 0;

    memset(&p, 0, sizeof(p));
    p.loop = nx_event_new();
    NX_REQUIRE(p.loop != NULL);
    p.timer = nx_event_add_timer(p.loop, 1, 0, -1, quit_timer_cb, &p);
    p.other = nx_event_add_timer(p.loop, 1, 0, 0, other_timer_cb, &p);
    p.defer = nx_event_add_defer(p.loop, 0, defer_cb, &p);
    NX_REQUIRE(p.timer != NULL);
    NX_REQUIRE(p.other != NULL);
    NX_REQUIRE(p.defer != NULL);
    sleep_ms(3);
    NX_CHECK_INT(nx_event_run(p.loop, 50), 3);

    /* A source registered and made ready after quit may exist, but explicit
     * nx_event_run() calls must return 0 without consuming it. */
    NX_REQUIRE(pipe(pipefd) == 0);
    late = nx_event_add_io(p.loop, pipefd[0], NX_EVENT_READ, 0,
                           post_quit_io_cb, &late_hits);
    NX_REQUIRE(late != NULL);
    NX_REQUIRE(write(pipefd[1], "x", 1) == 1);
    NX_CHECK_INT(nx_event_run(p.loop, 0), 0);
    NX_CHECK_INT(late_hits, 0);
    (void)nx_event_trigger(p.defer);
    NX_CHECK_INT(nx_event_run(p.loop, 0), 0);
    NX_CHECK_INT(p.defer_hits, 1);

    nx_event_source_free(p.timer);
    nx_event_source_free(p.other);
    nx_event_source_free(p.defer);
    nx_event_source_free(late);
    nx_event_free(p.loop);
    close(pipefd[0]);
    close(pipefd[1]);
}


static void nx_test_quit_next_generation_dispatches_new_sources(void)
{
    timer_probe p;
    nx_event_source *new_timer;

    memset(&p, 0, sizeof(p));
    p.loop = nx_event_new();
    NX_REQUIRE(p.loop != NULL);
    p.timer = nx_event_add_timer(p.loop, 1, 0, -1, quit_timer_cb, &p);
    p.defer = nx_event_add_defer(p.loop, 0, defer_cb, &p);
    NX_REQUIRE(p.timer != NULL);
    NX_REQUIRE(p.defer != NULL);
    sleep_ms(3);
    NX_CHECK_INT(nx_event_run(p.loop, 50), 2);
    NX_CHECK_INT(p.old_hits, 1);
    NX_CHECK_INT(p.defer_hits, 1);

    /* nx_event_loop_run() is the supported re-entry: it clears the stop flag
     * for a fresh generation, then dispatches a defer and Timer registered
     * after quit without replaying the old one-shot Timer. */
    new_timer = nx_event_add_timer(p.loop, 1, 0, 0, other_timer_cb, &p);
    NX_REQUIRE(new_timer != NULL);
    (void)nx_event_trigger(p.defer);
    NX_CHECK_INT(nx_event_loop_run(p.loop), 2);
    NX_CHECK_INT(p.old_hits, 1);
    NX_CHECK_INT(p.other_hits, 1);
    NX_CHECK_INT(p.defer_hits, 2);

    nx_event_source_free(p.timer);
    nx_event_source_free(p.defer);
    nx_event_source_free(new_timer);
    nx_event_free(p.loop);
}


static int periodic_to_one_shot_cb(nx_event_source *source, void *user)
{
    timer_probe *p = user;
    p->old_hits++;
    (void)nx_event_set_timer(source, 50, 0);
    return NX_EVENT_CONTINUE;
}

static void nx_test_periodic_callback_rearm_cancels_old_cadence(void)
{
    timer_probe p;

    memset(&p, 0, sizeof(p));
    p.loop = nx_event_new();
    NX_REQUIRE(p.loop != NULL);
    p.timer = nx_event_add_timer(p.loop, 1, 1, -1, periodic_to_one_shot_cb, &p);
    NX_REQUIRE(p.timer != NULL);
    sleep_ms(3);
    NX_CHECK_INT(nx_event_run(p.loop, 0), 1);
    NX_CHECK_INT(p.old_hits, 1);

    /* The callback replaced the periodic timer with a 50 ms one-shot. If the
     * old 1 ms cadence were still installed, this 10 ms wait would produce
     * more dispatches. */
    sleep_ms(10);
    NX_CHECK_INT(nx_event_run(p.loop, 0), 0);
    NX_CHECK_INT(p.old_hits, 1);

    nx_event_source_free(p.timer);
    nx_event_free(p.loop);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_rearm_replaces_ready_timer);
    NX_RUN(nx_test_io_frees_ready_timer);
    NX_RUN(nx_test_quit_keeps_ready_batch);
    NX_RUN(nx_test_run_after_quit_is_terminal);
    NX_RUN(nx_test_quit_next_generation_dispatches_new_sources);
    NX_RUN(nx_test_periodic_callback_rearm_cancels_old_cadence);
    NX_TEST_END();
}
