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

static int repriority_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    probe *p = user;
    char c = 0;

    if ((revents & NX_EVENT_READ) != 0) {
        ssize_t got = read(fd, &c, 1);
        (void)got;
    }
    p->hits++;
    (void)nx_event_set_priority(source, NX_EVENT_PRIORITY_MAX);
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

static void test_priority_change_does_not_repeat_event(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *source;
    probe p = {0};
    int pipefd[2];

    NX_REQUIRE(loop != NULL);
    NX_REQUIRE(pipe(pipefd) == 0);
    source = nx_event_add_io(loop, pipefd[0], NX_EVENT_READ, 0, repriority_cb, &p);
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

typedef struct {
    nx_event_source *other;
    int first;
    int second;
} rearm_probe;

static int rearm_first_cb(nx_event_source *source, void *user)
{
    rearm_probe *p = user;

    (void)source;
    p->first++;
    (void)nx_event_set_timer(p->other, 100, 0);
    return NX_EVENT_CONTINUE;
}

static int rearm_second_cb(nx_event_source *source, void *user)
{
    rearm_probe *p = user;

    (void)source;
    p->second++;
    return NX_EVENT_CONTINUE;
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

static void test_timer_rearm_suppresses_old_ready(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *first;
    nx_event_source *second;
    rearm_probe p = {0};

    NX_REQUIRE(loop != NULL);
    first = nx_event_add_timer(loop, 1, 0, 0, rearm_first_cb, &p);
    second = nx_event_add_timer(loop, 1, 0, 5, rearm_second_cb, &p);
    NX_REQUIRE(first != NULL);
    NX_REQUIRE(second != NULL);
    p.other = second;

    NX_CHECK_INT(nx_event_run(loop, 20), 1);
    NX_CHECK_INT(p.first, 1);
    NX_CHECK_INT(p.second, 0);

    NX_CHECK_INT(nx_event_run(loop, 200), 1);
    NX_CHECK_INT(p.second, 1);

    nx_event_source_free(first);
    nx_event_source_free(second);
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


typedef struct {
    nx_event_loop *loop;
    nx_event_source *other;
    int other_fd;
    int recycle_fd;
    nx_event_source *replacement;
    int first_hits;
    int other_hits;
    int replacement_hits;
} reentry_ctx;

static int replacement_io_cb(nx_event_source *source, int fd, unsigned revents, void *user);

static int recycle_other_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    reentry_ctx *ctx = user;
    char c = 0;
    (void)source;
    (void)revents;

    {
        ssize_t got = read(fd, &c, 1);
        (void)got;
    }
    ctx->first_hits++;
    nx_event_source_free(ctx->other);
    ctx->other = NULL;
    ctx->replacement = nx_event_add_io(ctx->loop, ctx->recycle_fd, NX_EVENT_READ, 5,
                                       replacement_io_cb, ctx);
    if (ctx->replacement != NULL) {
        ssize_t put = write(ctx->recycle_fd + 1, "y", 1);
        (void)put;
    }
    return NX_EVENT_CONTINUE;
}

static int toggle_other_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    reentry_ctx *ctx = user;
    char c = 0;
    (void)source;
    (void)revents;

    {
        ssize_t got = read(fd, &c, 1);
        (void)got;
    }
    ctx->first_hits++;
    (void)nx_event_disable(ctx->other);
    (void)nx_event_enable(ctx->other);
    return NX_EVENT_CONTINUE;
}

static int other_io_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    reentry_ctx *ctx = user;
    char c = 0;
    (void)source;
    (void)revents;

    {
        ssize_t got = read(fd, &c, 1);
        (void)got;
    }
    ctx->other_hits++;
    return NX_EVENT_CONTINUE;
}

static int replacement_io_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    reentry_ctx *ctx = user;
    char c = 0;
    (void)source;
    (void)revents;

    {
        ssize_t got = read(fd, &c, 1);
        (void)got;
    }
    ctx->replacement_hits++;
    return NX_EVENT_CONTINUE;
}

static void test_reused_slot_does_not_deliver_stale_event(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *first;
    reentry_ctx ctx;
    int first_pipe[2];
    int other_pipe[2];
    int recycle_pipe[2];

    NX_REQUIRE(loop != NULL);
    NX_REQUIRE(pipe(first_pipe) == 0);
    NX_REQUIRE(pipe(other_pipe) == 0);
    NX_REQUIRE(pipe(recycle_pipe) == 0);
    memset(&ctx, 0, sizeof(ctx));
    ctx.loop = loop;
    ctx.other_fd = other_pipe[0];
    ctx.recycle_fd = recycle_pipe[0];
    ctx.other = nx_event_add_io(loop, other_pipe[0], NX_EVENT_READ, 5, other_io_cb, &ctx);
    first = nx_event_add_io(loop, first_pipe[0], NX_EVENT_READ, 0, recycle_other_cb, &ctx);
    NX_REQUIRE(ctx.other != NULL);
    NX_REQUIRE(first != NULL);
    NX_REQUIRE(write(first_pipe[1], "x", 1) == 1);
    NX_REQUIRE(write(other_pipe[1], "x", 1) == 1);

    NX_CHECK_INT(nx_event_run(loop, 10), 1);
    NX_CHECK_INT(ctx.first_hits, 1);
    NX_CHECK_INT(ctx.other_hits, 0);
    NX_CHECK_INT(ctx.replacement_hits, 0);
    /* The recycled source only gets its own later event, never the stale one. */
    NX_CHECK_INT(nx_event_run(loop, 10), 1);
    NX_CHECK_INT(ctx.replacement_hits, 1);

    if (ctx.other != NULL) {
        nx_event_source_free(ctx.other);
    }
    nx_event_source_free(ctx.replacement);
    nx_event_free(loop);
    close(first_pipe[0]); close(first_pipe[1]);
    close(other_pipe[0]); close(other_pipe[1]);
    close(recycle_pipe[0]); close(recycle_pipe[1]);
}

static void test_disable_enable_does_not_deliver_old_event(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *first;
    reentry_ctx ctx;
    int first_pipe[2];
    int other_pipe[2];

    NX_REQUIRE(loop != NULL);
    NX_REQUIRE(pipe(first_pipe) == 0);
    NX_REQUIRE(pipe(other_pipe) == 0);
    memset(&ctx, 0, sizeof(ctx));
    ctx.loop = loop;
    ctx.other = nx_event_add_io(loop, other_pipe[0], NX_EVENT_READ, 5, other_io_cb, &ctx);
    first = nx_event_add_io(loop, first_pipe[0], NX_EVENT_READ, 0, toggle_other_cb, &ctx);
    NX_REQUIRE(ctx.other != NULL);
    NX_REQUIRE(first != NULL);
    NX_REQUIRE(write(first_pipe[1], "x", 1) == 1);
    NX_REQUIRE(write(other_pipe[1], "x", 1) == 1);

    NX_CHECK_INT(nx_event_run(loop, 10), 1);
    NX_CHECK_INT(ctx.first_hits, 1);
    NX_CHECK_INT(ctx.other_hits, 0);
    NX_CHECK_INT(nx_event_run(loop, 10), 1);
    NX_CHECK_INT(ctx.other_hits, 1);

    nx_event_source_free(ctx.other);
    nx_event_source_free(first);
    nx_event_free(loop);
    close(first_pipe[0]); close(first_pipe[1]);
    close(other_pipe[0]); close(other_pipe[1]);
}

static void test_disabled_sources_do_not_spin_loop(void)
{
    nx_event_loop *loop = nx_event_new();
    nx_event_source *defer;
    nx_event_source *io;
    int pipefd[2];

    NX_REQUIRE(loop != NULL);
    NX_REQUIRE(pipe(pipefd) == 0);
    defer = nx_event_add_defer(loop, 0, noop_defer, NULL);
    io = nx_event_add_io(loop, pipefd[0], NX_EVENT_READ, 0, noop_io, NULL);
    NX_REQUIRE(defer != NULL);
    NX_REQUIRE(io != NULL);
    NX_REQUIRE(nx_event_disable(io) == 0);
    NX_CHECK(!nx_event_has_waitable_sources(loop));
    NX_CHECK_INT(nx_event_loop_run(loop), 0);

    nx_event_source_free(io);
    nx_event_source_free(defer);
    nx_event_free(loop);
    close(pipefd[0]); close(pipefd[1]);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(test_io_read);
    NX_RUN(test_priority_change_does_not_repeat_event);
    NX_RUN(test_timer_and_rearm);
    NX_RUN(test_timer_rearm_suppresses_old_ready);
    NX_RUN(test_defer_priority);
    NX_RUN(test_disable_enable);
    NX_RUN(test_free_inside_callback);
    NX_RUN(test_waitable_sources);
    NX_RUN(test_reused_slot_does_not_deliver_stale_event);
    NX_RUN(test_disable_enable_does_not_deliver_old_event);
    NX_RUN(test_disabled_sources_do_not_spin_loop);
    NX_TEST_END();
}
