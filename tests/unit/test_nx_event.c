#define _POSIX_C_SOURCE 200809L

#include "../harness.h"
#include "nexora/event/event.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int hits;
    int order[8];
    int order_count;
} probe;

static int io_read_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    probe *p = user;
    char c = 0;
    (void)source;

    if ((revents & NX_EVENT_READ) != 0) {
        ssize_t got = read(fd, &c, 1);
        (void)got;
    }
    p->hits++;
    return NX_EVENT_CONTINUE;
}

static int timer_cb(nx_event_source *source, void *user)
{
    probe *p = user;
    (void)source;
    p->hits++;
    return NX_EVENT_CONTINUE;
}

static int defer_priority_one(nx_event_source *source, void *user)
{
    probe *p = user;
    (void)source;
    if (p->order_count < 8) {
        p->order[p->order_count++] = 1;
    }
    return NX_EVENT_CONTINUE;
}

static int defer_priority_five(nx_event_source *source, void *user)
{
    probe *p = user;
    (void)source;
    if (p->order_count < 8) {
        p->order[p->order_count++] = 5;
    }
    return NX_EVENT_CONTINUE;
}

static int self_free_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    probe *p = user;
    char c = 0;
    (void)revents;

    {
        ssize_t got = read(fd, &c, 1);
        (void)got;
    }
    p->hits++;
    nx_event_source_free(source);
    return NX_EVENT_CONTINUE;
}

static void test_io_read(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *source;
    probe p = {0};
    int pipefd[2];

    NX_REQUIRE(loop != NULL);
    NX_REQUIRE(pipe(pipefd) == 0);
    source = nx_event_add_io(loop, pipefd[0], NX_EVENT_READ, 0, io_read_cb, &p);
    NX_REQUIRE(source != NULL);
    NX_REQUIRE(write(pipefd[1], "x", 1) == 1);
    NX_CHECK_INT(nx_event_run(loop, 10), 1);
    NX_CHECK_INT(p.hits, 1);
    NX_CHECK_INT(nx_event_run(loop, 0), 0);

    nx_event_source_free(source);
    nx_event_free(loop);
    (void)close(pipefd[0]);
    (void)close(pipefd[1]);
}

static void test_timer_and_rearm(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *source;
    probe p = {0};

    NX_REQUIRE(loop != NULL);
    source = nx_event_add_timer(loop, 10, 0, 0, timer_cb, &p);
    NX_REQUIRE(source != NULL);
    NX_CHECK_INT(nx_event_run(loop, 50), 1);
    NX_CHECK_INT(p.hits, 1);

    NX_CHECK_INT(nx_event_set_timer(source, 1, 0), 0);
    NX_CHECK_INT(nx_event_run(loop, 20), 1);
    NX_CHECK_INT(p.hits, 2);

    nx_event_source_free(source);
    nx_event_free(loop);
}

static void test_defer_priority(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *low;
    nx_event_source *high;
    probe p = {0};

    NX_REQUIRE(loop != NULL);
    low = nx_event_add_defer(loop, 5, defer_priority_five, &p);
    high = nx_event_add_defer(loop, 1, defer_priority_one, &p);
    NX_REQUIRE(low != NULL);
    NX_REQUIRE(high != NULL);
    NX_CHECK_INT(nx_event_trigger(low), 0);
    NX_CHECK_INT(nx_event_trigger(high), 0);
    NX_CHECK_INT(nx_event_run(loop, 0), 2);
    NX_CHECK_INT(p.order[0], 1);
    NX_CHECK_INT(p.order[1], 5);

    nx_event_source_free(low);
    nx_event_source_free(high);
    nx_event_free(loop);
}

static void test_disable_enable(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *source;
    probe p = {0};
    int pipefd[2];

    NX_REQUIRE(loop != NULL);
    NX_REQUIRE(pipe(pipefd) == 0);
    source = nx_event_add_io(loop, pipefd[0], NX_EVENT_READ, 0, io_read_cb, &p);
    NX_REQUIRE(source != NULL);
    NX_CHECK_INT(nx_event_disable(source), 0);
    NX_REQUIRE(write(pipefd[1], "x", 1) == 1);
    NX_CHECK_INT(nx_event_run(loop, 10), 0);
    NX_CHECK_INT(p.hits, 0);
    NX_CHECK_INT(nx_event_enable(source), 0);
    NX_CHECK_INT(nx_event_run(loop, 10), 1);
    NX_CHECK_INT(p.hits, 1);

    nx_event_source_free(source);
    nx_event_free(loop);
    (void)close(pipefd[0]);
    (void)close(pipefd[1]);
}

static void test_free_inside_callback(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *source;
    probe p = {0};
    int pipefd[2];

    NX_REQUIRE(loop != NULL);
    NX_REQUIRE(pipe(pipefd) == 0);
    source = nx_event_add_io(loop, pipefd[0], NX_EVENT_READ, 0, self_free_cb, &p);
    NX_REQUIRE(source != NULL);
    NX_REQUIRE(write(pipefd[1], "x", 1) == 1);
    NX_CHECK_INT(nx_event_run(loop, 10), 1);
    NX_CHECK_INT(p.hits, 1);
    NX_CHECK_INT(nx_event_run(loop, 0), 0);

    nx_event_free(loop);
    (void)close(pipefd[0]);
    (void)close(pipefd[1]);
}

static int noop_io(nx_event_source *source, int fd, unsigned revents, void *user)
{
    (void)source;
    (void)fd;
    (void)revents;
    (void)user;
    return NX_EVENT_CONTINUE;
}

static int noop_defer(nx_event_source *source, void *user)
{
    (void)source;
    (void)user;
    return NX_EVENT_CONTINUE;
}

static void test_waitable_sources(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *defer;
    nx_event_source *io;
    int pipefd[2];

    NX_REQUIRE(loop != NULL);
    defer = nx_event_add_defer(loop, 0, noop_defer, NULL);
    NX_REQUIRE(defer != NULL);
    NX_CHECK(!nx_event_has_waitable_sources(loop));

    NX_REQUIRE(pipe(pipefd) == 0);
    io = nx_event_add_io(loop, pipefd[0], NX_EVENT_READ, 0, noop_io, NULL);
    NX_REQUIRE(io != NULL);
    NX_CHECK(nx_event_has_waitable_sources(loop));
    nx_event_source_free(io);
    NX_CHECK(!nx_event_has_waitable_sources(loop));

    nx_event_source_free(defer);
    close(pipefd[0]);
    close(pipefd[1]);
    nx_event_free(loop);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_io_read);
    NX_RUN(test_timer_and_rearm);
    NX_RUN(test_defer_priority);
    NX_RUN(test_disable_enable);
    NX_RUN(test_free_inside_callback);
    NX_RUN(test_waitable_sources);
    NX_TEST_END();
}
