/* Structured lifecycle events and a bounded, non-blocking consumer bus.
 *
 * Producers (the Service Manager and the runtime control loop) only copy a
 * small record into a fixed ring. They never format or write while holding
 * lifecycle ownership, so a slow log file, a disconnected IPC subscriber or a
 * full subscriber queue cannot stall a state transition.
 *
 * Consumers pull records from the ring:
 *   - the structured log drains at most a bounded number per loop;
 *   - IPC subscriptions replay from a per-client sequence number;
 *   - a full ring drops the oldest records and exposes a dropped counter.
 */
#ifndef NEXORA_SERVICE_EVENT_H
#define NEXORA_SERVICE_EVENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nexora/common/error.h"
#include "nexora/config/unit.h"
#include "nexora/log/log.h"
#include "nexora/service/state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_EVENT_QUEUE_MAX 128
#define NX_EVENT_MESSAGE_MAX 160
#define NX_EVENT_MODULE_MAX 16
#define NX_EVENT_LOG_LINE_MAX 640
/* How often one record may be retried against a failing sink before the drain
 * gives up on it; without this a permanently unwritable record would block
 * every later event. */
#define NX_EVENT_LOG_RETRY_MAX 3

typedef enum {
    NX_EVENT_STATE = 0,
    NX_EVENT_OPERATION,
    NX_EVENT_ACTIVATION,
    NX_EVENT_TIMER,
    NX_EVENT_IPC,
    NX_EVENT_LOG
} nx_event_type;

typedef struct {
    uint64_t seq;          /* assigned by the bus; 0 means "not published" */
    uint64_t timestamp_ms; /* CLOCK_MONOTONIC milliseconds */
    uint64_t wall_ms;      /* CLOCK_REALTIME milliseconds; the record timestamp */
    uint64_t request_id;
    nx_event_type type;
    char module[NX_EVENT_MODULE_MAX];
    char unit[NX_UNIT_NAME_MAX];
    nx_service_state old_state;
    nx_service_state new_state;
    nx_service_phase phase;
    nx_error result;
    int pid;
    char message[NX_EVENT_MESSAGE_MAX];
} nx_event;

typedef struct {
    nx_event events[NX_EVENT_QUEUE_MAX];
    size_t head;
    size_t count;
    uint64_t next_seq;
    uint64_t dropped;
    uint64_t log_failures; /* retry attempts that ended because the log failed */
    uint64_t log_lost;     /* events given up after NX_EVENT_LOG_RETRY_MAX attempts */
    uint64_t stalled_seq;
    unsigned stalled_hits;
} nx_event_bus;

void nx_event_bus_init(nx_event_bus *bus);

/* Copy one record into the ring and assign its sequence number. Returns false
 * only for invalid arguments; a full ring drops the oldest record instead of
 * blocking the producer. */
bool nx_event_bus_publish(nx_event_bus *bus, nx_event event);

/* Copy the oldest record without removing it. */
bool nx_event_bus_peek(const nx_event_bus *bus, nx_event *out);

/* Remove the oldest record. */
bool nx_event_bus_pop(nx_event_bus *bus, nx_event *out);

/* Copy a record by sequence number if it is still in the ring. */
bool nx_event_bus_find(const nx_event_bus *bus, uint64_t seq, nx_event *out);
uint64_t nx_event_bus_latest(const nx_event_bus *bus);
uint64_t nx_event_bus_oldest(const nx_event_bus *bus);
uint64_t nx_event_bus_dropped(const nx_event_bus *bus);
uint64_t nx_event_bus_log_failures(const nx_event_bus *bus);
uint64_t nx_event_bus_log_lost(const nx_event_bus *bus);

/* Sink ownership, formatting and rotation live in nexora/log/log.h; the
 * event layer only adapts an nx_event into an nx_log_record. */

/* Format one event as a JSON line and write it best-effort. The record is
 * stamped with the event's own wall clock time, so queue latency never moves
 * an event in the log. A failed write is reported to the caller (dropped) and
 * the event stays queued, see nx_event_bus_drain_log. */
bool nx_log_event(nx_log_sink *log, const nx_event *event);

/* Drain up to `limit` records into the sink. An event is only removed from the
 * ring after its record was written, so a failing sink keeps the event for a
 * later attempt instead of losing it. The first failure ends this drain pass
 * (the caller loop must not spin), and is counted in `log_failures`. */
size_t nx_event_bus_drain_log(nx_event_bus *bus, nx_log_sink *log, size_t limit);

const char *nx_event_type_name(nx_event_type type);

/* The Service Manager calls this after every legal state transition and after
 * each control operation. A hook must copy what it needs and return promptly;
 * the runtime hook publishes into nx_event_bus. */
typedef void (*nx_event_hook)(void *ctx, const nx_event *event);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_SERVICE_EVENT_H */
