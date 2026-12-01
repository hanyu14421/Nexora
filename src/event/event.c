#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/event/event.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

typedef enum {
    NX_EVENT_KIND_IO = 0,
    NX_EVENT_KIND_TIMER,
    NX_EVENT_KIND_DEFER
} nx_event_kind;

struct nx_event_source {
    nx_event_loop *loop;
    bool used;
    bool enabled;
    bool pending; /* defer only */
    uint64_t generation;
    uint64_t epoch; /* enable/disable era for ready records */
    nx_event_kind kind;
    int fd;       /* IO caller fd or owned timerfd; -1 for defer */
    bool owns_fd; /* timerfd created by this module */
    bool timer_armed;
    unsigned flags;
    int priority;
    uint64_t delay_ms;
    uint64_t interval_ms;
    nx_event_io_cb io_cb;
    nx_event_timer_cb timer_cb;
    nx_event_defer_cb defer_cb;
    void *user;
};

struct nx_event_loop {
    int epoll_fd;
    bool quit;
    nx_event_source sources[NX_EVENT_MAX_SOURCES];
};

typedef struct {
    uint64_t token;
    uint64_t epoch;
    unsigned revents;
} nx_event_ready;

static uint64_t source_token(const nx_event_source *source, size_t index)
{
    return (source->generation << 8) | (uint64_t)index;
}

static nx_event_source *token_source(nx_event_loop *loop, uint64_t token)
{
    size_t index = (size_t)(token & 0xffu);
    uint64_t generation = token >> 8;

    if (index >= NX_EVENT_MAX_SOURCES) {
        return NULL;
    }
    if (!loop->sources[index].used || loop->sources[index].generation != generation) {
        return NULL;
    }
    return &loop->sources[index];
}

static nx_event_source *alloc_source(nx_event_loop *loop)
{
    size_t i;

    for (i = 0; i < NX_EVENT_MAX_SOURCES; i++) {
        nx_event_source *source = &loop->sources[i];
        if (!source->used) {
            uint64_t generation = source->generation;

            memset(source, 0, sizeof(*source));
            source->loop = loop;
            source->used = true;
            source->enabled = true;
            source->fd = -1;
            source->generation = generation == 0 ? 1 : generation;
            source->epoch = 1;
            return source;
        }
    }
    return NULL;
}

static size_t source_index(const nx_event_loop *loop, const nx_event_source *source)
{
    return (size_t)(source - loop->sources);
}

static unsigned epoll_flags(const nx_event_source *source)
{
    unsigned events = 0;

    if ((source->flags & NX_EVENT_READ) != 0) {
        events |= EPOLLIN;
    }
    if ((source->flags & NX_EVENT_WRITE) != 0) {
        events |= EPOLLOUT;
    }
    if ((source->flags & NX_EVENT_EDGE) != 0) {
        events |= EPOLLET;
    }
    return events;
}

static int register_source(nx_event_source *source)
{
    struct epoll_event event;

    if (source->fd < 0) {
        return 0; /* defer */
    }
    memset(&event, 0, sizeof(event));
    event.events = source->kind == NX_EVENT_KIND_TIMER ? EPOLLIN : epoll_flags(source);
    event.data.u64 = source_token(source, source_index(source->loop, source));
    if (epoll_ctl(source->loop->epoll_fd, EPOLL_CTL_ADD, source->fd, &event) != 0) {
        return -1;
    }
    return 0;
}

static void unregister_source(nx_event_source *source)
{
    if (source->fd < 0) {
        return;
    }
    (void)epoll_ctl(source->loop->epoll_fd, EPOLL_CTL_DEL, source->fd, NULL);
}

static int arm_timer(nx_event_source *source, uint64_t delay_ms, uint64_t interval_ms)
{
    struct itimerspec spec;

    memset(&spec, 0, sizeof(spec));
    if (delay_ms > 0 || interval_ms > 0) {
        spec.it_value.tv_sec = (time_t)(delay_ms / 1000u);
        spec.it_value.tv_nsec = (long)((delay_ms % 1000u) * 1000000u);
        if (delay_ms == 0) {
            spec.it_value.tv_nsec = 1; /* zero would disarm the timerfd */
        }
        spec.it_interval.tv_sec = (time_t)(interval_ms / 1000u);
        spec.it_interval.tv_nsec = (long)((interval_ms % 1000u) * 1000000u);
    }
    if (timerfd_settime(source->fd, 0, &spec, NULL) != 0) {
        return -1;
    }
    source->timer_armed = delay_ms > 0 || interval_ms > 0;
    return 0;
}

nx_event_loop *nx_event_new(void)
{
    nx_event_loop *loop = calloc(1, sizeof(*loop));

    if (loop == NULL) {
        return NULL;
    }
    loop->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    if (loop->epoll_fd < 0) {
        free(loop);
        return NULL;
    }
    return loop;
}

void nx_event_free(nx_event_loop *loop)
{
    size_t i;

    if (loop == NULL) {
        return;
    }
    for (i = 0; i < NX_EVENT_MAX_SOURCES; i++) {
        nx_event_source *source = &loop->sources[i];
        if (source->used && source->owns_fd && source->fd >= 0) {
            close(source->fd);
        }
    }
    close(loop->epoll_fd);
    free(loop);
}

nx_event_source *nx_event_add_io(nx_event_loop *loop, int fd, unsigned flags, int priority,
                                 nx_event_io_cb cb, void *user)
{
    nx_event_source *source;

    if (loop == NULL || fd < 0 || cb == NULL || priority < NX_EVENT_PRIORITY_MIN ||
        priority > NX_EVENT_PRIORITY_MAX ||
        (flags & (NX_EVENT_READ | NX_EVENT_WRITE)) == 0 ||
        (flags & ~(NX_EVENT_READ | NX_EVENT_WRITE | NX_EVENT_EDGE)) != 0) {
        return NULL;
    }
    source = alloc_source(loop);
    if (source == NULL) {
        return NULL;
    }
    source->kind = NX_EVENT_KIND_IO;
    source->fd = fd;
    source->flags = flags;
    source->priority = priority;
    source->io_cb = cb;
    source->user = user;
    if (register_source(source) != 0) {
        source->used = false;
        return NULL;
    }
    return source;
}

nx_event_source *nx_event_add_timer(nx_event_loop *loop, uint64_t delay_ms, uint64_t interval_ms,
                                    int priority, nx_event_timer_cb cb, void *user)
{
    nx_event_source *source;
    int fd;

    if (loop == NULL || cb == NULL || priority < NX_EVENT_PRIORITY_MIN ||
        priority > NX_EVENT_PRIORITY_MAX) {
        return NULL;
    }
    fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (fd < 0) {
        return NULL;
    }
    source = alloc_source(loop);
    if (source == NULL) {
        close(fd);
        return NULL;
    }
    source->kind = NX_EVENT_KIND_TIMER;
    source->fd = fd;
    source->owns_fd = true;
    source->flags = NX_EVENT_READ;
    source->priority = priority;
    source->delay_ms = delay_ms;
    source->interval_ms = interval_ms;
    source->timer_cb = cb;
    source->user = user;
    if (register_source(source) != 0) {
        close(fd);
        source->used = false;
        return NULL;
    }
    if (arm_timer(source, delay_ms, interval_ms) != 0) {
        nx_event_source_free(source);
        return NULL;
    }
    return source;
}

nx_event_source *nx_event_add_defer(nx_event_loop *loop, int priority, nx_event_defer_cb cb,
                                    void *user)
{
    nx_event_source *source;

    if (loop == NULL || cb == NULL || priority < NX_EVENT_PRIORITY_MIN ||
        priority > NX_EVENT_PRIORITY_MAX) {
        return NULL;
    }
    source = alloc_source(loop);
    if (source == NULL) {
        return NULL;
    }
    source->kind = NX_EVENT_KIND_DEFER;
    source->fd = -1;
    source->priority = priority;
    source->defer_cb = cb;
    source->user = user;
    return source;
}

void nx_event_source_free(nx_event_source *source)
{
    nx_event_loop *loop;

    if (source == NULL || !source->used) {
        return;
    }
    loop = source->loop;
    unregister_source(source);
    if (source->owns_fd && source->fd >= 0) {
        close(source->fd);
    }
    source->used = false;
    source->enabled = false;
    source->timer_armed = false;
    source->pending = false;
    source->fd = -1;
    source->owns_fd = false;
    source->generation++;
    if (source->generation == 0) {
        source->generation = 1;
    }
    source->epoch++;
    if (source->epoch == 0) {
        source->epoch = 1;
    }
    (void)loop;
}

int nx_event_enable(nx_event_source *source)
{
    if (source == NULL || !source->used) {
        return NX_EVENT_ABORT;
    }
    if (source->enabled) {
        return 0;
    }
    if (source->kind == NX_EVENT_KIND_IO) {
        if (register_source(source) != 0) {
            return NX_EVENT_ABORT;
        }
    } else if (source->kind == NX_EVENT_KIND_TIMER) {
        if (arm_timer(source, source->delay_ms, source->interval_ms) != 0) {
            return NX_EVENT_ABORT;
        }
    } else {
        source->pending = false;
    }
    source->enabled = true;
    source->epoch++;
    return 0;
}

int nx_event_disable(nx_event_source *source)
{
    if (source == NULL || !source->used) {
        return NX_EVENT_ABORT;
    }
    if (!source->enabled) {
        return 0;
    }
    if (source->kind == NX_EVENT_KIND_IO) {
        unregister_source(source);
    } else if (source->kind == NX_EVENT_KIND_TIMER) {
        if (arm_timer(source, 0, 0) != 0) {
            return NX_EVENT_ABORT;
        }
    } else {
        source->pending = false;
    }
    source->enabled = false;
    source->epoch++;
    return 0;
}

int nx_event_set_timer(nx_event_source *source, uint64_t delay_ms, uint64_t interval_ms)
{
    if (source == NULL || !source->used || source->kind != NX_EVENT_KIND_TIMER) {
        return NX_EVENT_ABORT;
    }
    {
        uint64_t old_delay = source->delay_ms;
        uint64_t old_interval = source->interval_ms;
        bool old_enabled = source->enabled;

        source->delay_ms = delay_ms;
        source->interval_ms = interval_ms;
        if (arm_timer(source, delay_ms, interval_ms) != 0) {
            source->delay_ms = old_delay;
            source->interval_ms = old_interval;
            source->enabled = old_enabled;
            return NX_EVENT_ABORT;
        }
        source->enabled = true;
        if (!old_enabled) {
            source->epoch++;
        }
    }
    return 0;
}

int nx_event_set_priority(nx_event_source *source, int priority)
{
    if (source == NULL || !source->used || priority < NX_EVENT_PRIORITY_MIN ||
        priority > NX_EVENT_PRIORITY_MAX) {
        return NX_EVENT_ABORT;
    }
    source->priority = priority;
    return 0;
}

int nx_event_trigger(nx_event_source *source)
{
    if (source == NULL || !source->used) {
        return NX_EVENT_ABORT;
    }
    if (source->kind == NX_EVENT_KIND_DEFER) {
        source->pending = true;
    }
    return 0;
}

static unsigned map_revents(unsigned epoll_revents)
{
    unsigned revents = 0;

    if ((epoll_revents & (EPOLLIN | EPOLLRDHUP)) != 0) {
        revents |= NX_EVENT_READ;
    }
    if ((epoll_revents & EPOLLOUT) != 0) {
        revents |= NX_EVENT_WRITE;
    }
    if ((epoll_revents & EPOLLERR) != 0) {
        revents |= NX_EVENT_ERROR;
    }
    if ((epoll_revents & (EPOLLHUP | EPOLLRDHUP)) != 0) {
        revents |= NX_EVENT_HANGUP;
    }
    return revents;
}

static int dispatch_ready(nx_event_loop *loop, const nx_event_ready *ready, size_t ready_count)
{
    int priority;
    int dispatched = 0;

    for (priority = NX_EVENT_PRIORITY_MIN; priority <= NX_EVENT_PRIORITY_MAX; priority++) {
        size_t i;
        for (i = 0; i < ready_count; i++) {
            nx_event_source *source = token_source(loop, ready[i].token);
            int rc;

            if (source == NULL || !source->enabled || source->epoch != ready[i].epoch ||
                source->priority != priority) {
                continue;
            }
            if (source->kind == NX_EVENT_KIND_IO) {
                rc = source->io_cb(source, source->fd, ready[i].revents, source->user);
            } else if (source->kind == NX_EVENT_KIND_TIMER) {
                uint64_t expirations = 0;
                ssize_t got = read(source->fd, &expirations, sizeof(expirations));
                (void)got;
                if (source->interval_ms == 0) {
                    source->timer_armed = false; /* one-shot: wait for explicit rearm */
                }
                rc = source->timer_cb(source, source->user);
            } else {
                continue;
            }
            if (rc < 0) {
                loop->quit = true;
                return NX_EVENT_ABORT;
            }
            dispatched++;
        }
    }
    return dispatched;
}

static int dispatch_defers(nx_event_loop *loop)
{
    int priority;
    int dispatched = 0;

    for (priority = NX_EVENT_PRIORITY_MIN; priority <= NX_EVENT_PRIORITY_MAX; priority++) {
        size_t i;
        for (i = 0; i < NX_EVENT_MAX_SOURCES; i++) {
            nx_event_source *source = &loop->sources[i];
            int rc;

            if (!source->used || source->kind != NX_EVENT_KIND_DEFER ||
                !source->enabled || !source->pending || source->priority != priority) {
                continue;
            }
            source->pending = false;
            rc = source->defer_cb(source, source->user);
            if (rc < 0) {
                loop->quit = true;
                return NX_EVENT_ABORT;
            }
            dispatched++;
        }
    }
    return dispatched;
}

static bool has_sources(const nx_event_loop *loop)
{
    size_t i;
    for (i = 0; i < NX_EVENT_MAX_SOURCES; i++) {
        if (loop->sources[i].used) {
            return true;
        }
    }
    return false;
}

static bool has_waitable_sources(const nx_event_loop *loop)
{
    size_t i;
    for (i = 0; i < NX_EVENT_MAX_SOURCES; i++) {
        const nx_event_source *source = &loop->sources[i];
        if (!source->used || !source->enabled) {
            continue;
        }
        if (source->kind == NX_EVENT_KIND_IO) {
            return true;
        }
        if (source->kind == NX_EVENT_KIND_TIMER && source->timer_armed) {
            return true;
        }
    }
    return false;
}

static bool has_pending_defer(const nx_event_loop *loop)
{
    size_t i;
    for (i = 0; i < NX_EVENT_MAX_SOURCES; i++) {
        const nx_event_source *source = &loop->sources[i];
        if (source->used && source->enabled && source->kind == NX_EVENT_KIND_DEFER &&
            source->pending) {
            return true;
        }
    }
    return false;
}

int nx_event_run(nx_event_loop *loop, int timeout_ms)
{
    struct epoll_event events[NX_EVENT_MAX_SOURCES];
    nx_event_ready ready[NX_EVENT_MAX_SOURCES];
    size_t ready_count = 0;
    int pr;
    int dispatched;
    int i;

    if (loop == NULL) {
        return NX_EVENT_ABORT;
    }
    if (!has_sources(loop)) {
        return 0;
    }
    if (!has_waitable_sources(loop)) {
        if (!has_pending_defer(loop)) {
            return 0;
        }
        timeout_ms = 0;
    } else if (timeout_ms < 0 && has_pending_defer(loop)) {
        timeout_ms = 0;
    }
    pr = epoll_wait(loop->epoll_fd, events, NX_EVENT_MAX_SOURCES, timeout_ms);
    if (pr < 0) {
        if (errno == EINTR) {
            return 0;
        }
        return NX_EVENT_ABORT;
    }
    for (i = 0; i < pr; i++) {
        nx_event_source *source = token_source(loop, events[i].data.u64);
        unsigned revents = map_revents(events[i].events);

        if (source == NULL || !source->enabled) {
            continue;
        }
        if (source->kind == NX_EVENT_KIND_DEFER) {
            continue;
        }
        ready[ready_count].token = source_token(source, source_index(loop, source));
        ready[ready_count].epoch = source->epoch;
        ready[ready_count].revents = revents;
        ready_count++;
    }
    dispatched = dispatch_ready(loop, ready, ready_count);
    if (dispatched < 0) {
        return NX_EVENT_ABORT;
    }
    {
        int deferred = dispatch_defers(loop);
        if (deferred < 0) {
            return NX_EVENT_ABORT;
        }
        dispatched += deferred;
    }
    return dispatched;
}

bool nx_event_has_waitable_sources(const nx_event_loop *loop)
{
    size_t i;

    if (loop == NULL) {
        return false;
    }
    for (i = 0; i < NX_EVENT_MAX_SOURCES; i++) {
        const nx_event_source *source = &loop->sources[i];

        if (!source->used || !source->enabled) {
            continue;
        }
        if (source->kind == NX_EVENT_KIND_IO) {
            return true;
        }
        if (source->kind == NX_EVENT_KIND_TIMER && source->timer_armed) {
            return true;
        }
    }
    return false;
}

int nx_event_loop_run(nx_event_loop *loop)
{
    int total = 0;

    if (loop == NULL) {
        return NX_EVENT_ABORT;
    }
    loop->quit = false;
    while (!loop->quit) {
        int rc = nx_event_run(loop, -1);
        if (rc < 0) {
            return NX_EVENT_ABORT;
        }
        total += rc;
        if (!has_sources(loop)) {
            break;
        }
        /* Disabled IO sources and unarmed timers are not waitable. Returning
         * from nx_event_run() must not turn the outer loop into a spin. */
        if (rc == 0 && !has_waitable_sources(loop) && !has_pending_defer(loop)) {
            break;
        }
    }
    return total;
}

void nx_event_quit(nx_event_loop *loop)
{
    if (loop != NULL) {
        loop->quit = true;
    }
}
