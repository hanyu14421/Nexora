/* Minimal sd-event-shaped event loop for Nexora.
 *
 * This is intentionally not a libsystemd dependency. It implements the
 * parts of the sd-event model Nexora needs: epoll-backed IO sources, timer
 * sources backed by timerfd, deferred sources, priorities, enable/disable,
 * and a bounded fixed-capacity source table. It never owns file descriptors
 * passed by callers; timerfd descriptors created here are owned here.
 *
 * The API is shaped after sd_event/sd_event_source but uses Nexora names and
 * static allocation. Callbacks run on the thread that calls nx_event_run().
 */
#ifndef NEXORA_EVENT_EVENT_H
#define NEXORA_EVENT_EVENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX_EVENT_MAX_SOURCES 64
#define NX_EVENT_PRIORITY_MIN (-64)
#define NX_EVENT_PRIORITY_MAX 63

typedef struct nx_event_loop nx_event_loop;
typedef struct nx_event_source nx_event_source;

/* IO readiness bits. NX_EVENT_EDGE switches the source to EPOLLET. */
typedef enum {
    NX_EVENT_READ = 1u << 0,
    NX_EVENT_WRITE = 1u << 1,
    NX_EVENT_EDGE = 1u << 2
} nx_event_io_flags;

/* revents uses the same READ/WRITE bits plus ERROR/HANGUP. */
typedef enum {
    NX_EVENT_ERROR = 1u << 3,
    NX_EVENT_HANGUP = 1u << 4
} nx_event_revents;

#define NX_EVENT_CONTINUE 0
#define NX_EVENT_ABORT (-1)

typedef int (*nx_event_io_cb)(nx_event_source *source, int fd, unsigned revents, void *user);
typedef int (*nx_event_timer_cb)(nx_event_source *source, void *user);
typedef int (*nx_event_defer_cb)(nx_event_source *source, void *user);

nx_event_loop *nx_event_new(void);
void nx_event_free(nx_event_loop *loop);

/* Caller keeps ownership of fd. flags selects READ/WRITE and optional EDGE.
 * Returns NULL on invalid input, duplicate fd, or full source table. */
nx_event_source *nx_event_add_io(nx_event_loop *loop, int fd, unsigned flags, int priority,
                                 nx_event_io_cb cb, void *user);
/* delay_ms is relative to now; interval_ms=0 is one-shot, otherwise the
 * timerfd repeats. delay_ms=0 arms immediately. */
nx_event_source *nx_event_add_timer(nx_event_loop *loop, uint64_t delay_ms, uint64_t interval_ms,
                                    int priority, nx_event_timer_cb cb, void *user);
/* Defer sources have no fd and run only after nx_event_trigger() marks them
 * pending. They are useful for work that must not run inside an IO callback. */
nx_event_source *nx_event_add_defer(nx_event_loop *loop, int priority, nx_event_defer_cb cb,
                                    void *user);

/* Removes the source and closes its own timerfd (if any). Safe to call from
 * its own callback: the dispatch table validates source generation. */
void nx_event_source_free(nx_event_source *source);

int nx_event_enable(nx_event_source *source);
int nx_event_disable(nx_event_source *source);
/* Re-arm a timer source. Returns NX_EVENT_ABORT for non-timer sources. */
int nx_event_set_timer(nx_event_source *source, uint64_t delay_ms, uint64_t interval_ms);
int nx_event_set_priority(nx_event_source *source, int priority);

/* Marks a defer source pending. Triggering an IO/timer source is a no-op
 * returning 0; this keeps callers from branching on source kind. */
int nx_event_trigger(nx_event_source *source);

/* timeout_ms < 0 waits forever, 0 polls once. Returns the number of sources
 * dispatched, or NX_EVENT_ABORT if a callback aborted or epoll failed. */
int nx_event_run(nx_event_loop *loop, int timeout_ms);
bool nx_event_has_waitable_sources(const nx_event_loop *loop);
/* Runs until nx_event_quit() or a callback returns NX_EVENT_ABORT. */
int nx_event_loop_run(nx_event_loop *loop);
void nx_event_quit(nx_event_loop *loop);

#ifdef __cplusplus
}
#endif
#endif
