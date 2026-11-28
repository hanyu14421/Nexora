#define _POSIX_C_SOURCE 200809L

#include "nexora/service/event.h"

#include <string.h>
#include <time.h>

static uint64_t monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static size_t ring_index(const nx_event_bus *bus, size_t offset)
{
    return (bus->head + offset) % NX_EVENT_QUEUE_MAX;
}

void nx_event_bus_init(nx_event_bus *bus)
{
    if (bus == NULL) {
        return;
    }
    memset(bus, 0, sizeof(*bus));
    bus->next_seq = 1;
}

bool nx_event_bus_publish(nx_event_bus *bus, nx_event event)
{
    size_t tail;

    if (bus == NULL) {
        return false;
    }
    if (event.timestamp_ms == 0) {
        event.timestamp_ms = monotonic_ms();
    }
    event.seq = bus->next_seq++;
    if (bus->count == NX_EVENT_QUEUE_MAX) {
        bus->head = (bus->head + 1) % NX_EVENT_QUEUE_MAX;
        bus->count--;
        bus->dropped++;
    }
    tail = ring_index(bus, bus->count);
    bus->events[tail] = event;
    bus->count++;
    return true;
}

bool nx_event_bus_peek(const nx_event_bus *bus, nx_event *out)
{
    if (bus == NULL || out == NULL || bus->count == 0) {
        return false;
    }
    *out = bus->events[bus->head];
    return true;
}

bool nx_event_bus_pop(nx_event_bus *bus, nx_event *out)
{
    if (!nx_event_bus_peek(bus, out)) {
        return false;
    }
    bus->head = (bus->head + 1) % NX_EVENT_QUEUE_MAX;
    bus->count--;
    return true;
}

bool nx_event_bus_find(const nx_event_bus *bus, uint64_t seq, nx_event *out)
{
    size_t i;

    if (bus == NULL || out == NULL || seq == 0) {
        return false;
    }
    for (i = 0; i < bus->count; i++) {
        const nx_event *event = &bus->events[ring_index(bus, i)];
        if (event->seq == seq) {
            *out = *event;
            return true;
        }
    }
    return false;
}

uint64_t nx_event_bus_latest(const nx_event_bus *bus)
{
    if (bus == NULL || bus->next_seq == 0) {
        return 0;
    }
    return bus->next_seq - 1;
}

uint64_t nx_event_bus_oldest(const nx_event_bus *bus)
{
    if (bus == NULL || bus->count == 0) {
        return 0;
    }
    return bus->events[bus->head].seq;
}

uint64_t nx_event_bus_dropped(const nx_event_bus *bus)
{
    return bus == NULL ? 0 : bus->dropped;
}

const char *nx_event_type_name(nx_event_type type)
{
    switch (type) {
    case NX_EVENT_STATE:
        return "state";
    case NX_EVENT_OPERATION:
        return "operation";
    case NX_EVENT_ACTIVATION:
        return "activation";
    case NX_EVENT_TIMER:
        return "timer";
    case NX_EVENT_IPC:
        return "ipc";
    case NX_EVENT_LOG:
        return "log";
    default:
        return "unknown";
    }
}

static nx_log_level event_level(const nx_event *event)
{
    switch (event->type) {
    case NX_EVENT_STATE:
        if (event->new_state == NX_SERVICE_FAILED) {
            return NX_LOG_WARN;
        }
        return NX_LOG_INFO;
    case NX_EVENT_OPERATION:
        return event->result == NX_OK ? NX_LOG_INFO : NX_LOG_WARN;
    case NX_EVENT_ACTIVATION:
    case NX_EVENT_TIMER:
        return NX_LOG_NOTICE;
    case NX_EVENT_IPC:
        return NX_LOG_INFO;
    case NX_EVENT_LOG:
        return NX_LOG_WARN;
    default:
        return NX_LOG_INFO;
    }
}

bool nx_log_event(nx_log_sink *log, const nx_event *event)
{
    nx_log_record record;

    if (log == NULL || event == NULL || log->fd < 0) {
        return false;
    }
    memset(&record, 0, sizeof(record));
    record.level = event_level(event);
    record.module = event->module;
    record.unit = event->unit;
    record.type = nx_event_type_name(event->type);
    record.old_state = nx_service_state_name(event->old_state);
    record.new_state = nx_service_state_name(event->new_state);
    record.phase = nx_service_phase_name(event->phase);
    record.result = nx_error_name(event->result);
    record.pid = event->pid > 0 ? event->pid : -1;
    record.has_request_id = event->request_id != 0;
    record.request_id = event->request_id;
    record.message = event->message;
    return nx_log_write(log, &record);
}

size_t nx_event_bus_drain_log(nx_event_bus *bus, nx_log_sink *log, size_t limit)
{
    size_t n = 0;
    nx_event event;

    while (n < limit && nx_event_bus_pop(bus, &event)) {
        (void)nx_log_event(log, &event);
        n++;
    }
    return n;
}
