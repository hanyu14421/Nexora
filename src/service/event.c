#define _POSIX_C_SOURCE 200809L

#include "nexora/service/event.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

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

const char *nx_log_level_name(nx_log_level level)
{
    switch (level) {
    case NX_LOG_DEBUG:
        return "debug";
    case NX_LOG_INFO:
        return "info";
    case NX_LOG_NOTICE:
        return "notice";
    case NX_LOG_WARN:
        return "warn";
    case NX_LOG_ERROR:
        return "error";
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

static void append_sanitized(char *dst, size_t cap, const char *src)
{
    size_t used = strlen(dst);
    size_t i = 0;

    while (src != NULL && src[i] != '\0' && used + 1 < cap) {
        unsigned char ch = (unsigned char)src[i++];
        char out = (char)ch;
        if (ch == '"' || ch == '\\') {
            out = '\'';
        } else if (ch < 0x20 || ch == 0x7f) {
            out = ' ';
        }
        dst[used++] = out;
    }
    dst[used] = '\0';
}

void nx_log_init(nx_log_sink *log)
{
    if (log == NULL) {
        return;
    }
    memset(log, 0, sizeof(*log));
    log->fd = -1;
    log->min_level = NX_LOG_INFO;
}

nx_error nx_log_open(nx_log_sink *log, const char *path, nx_log_level min_level,
                     const char *unit_filter)
{
    int fd;

    if (log == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_log_close(log);
    nx_log_init(log);
    log->min_level = min_level;
    if (unit_filter != NULL) {
        (void)snprintf(log->unit, sizeof(log->unit), "%s", unit_filter);
    }
    if (path == NULL || path[0] == '\0' || strcmp(path, "-") == 0) {
        log->fd = STDERR_FILENO;
        log->owns_fd = false;
        return NX_OK;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NONBLOCK, 0640);
    if (fd < 0) {
        return NX_ERR_IO;
    }
    log->fd = fd;
    log->owns_fd = true;
    return NX_OK;
}

void nx_log_set_filter(nx_log_sink *log, nx_log_level min_level, const char *unit_filter,
                       const char *module_filter)
{
    if (log == NULL) {
        return;
    }
    log->min_level = min_level;
    log->unit[0] = '\0';
    log->module[0] = '\0';
    if (unit_filter != NULL && unit_filter[0] != '\0') {
        (void)snprintf(log->unit, sizeof(log->unit), "%s", unit_filter);
    }
    if (module_filter != NULL && module_filter[0] != '\0') {
        (void)snprintf(log->module, sizeof(log->module), "%s", module_filter);
    }
}

void nx_log_close(nx_log_sink *log)
{
    if (log == NULL) {
        return;
    }
    if (log->owns_fd && log->fd >= 0) {
        (void)close(log->fd);
    }
    log->fd = -1;
    log->owns_fd = false;
}

bool nx_log_event(nx_log_sink *log, const nx_event *event)
{
    char line[NX_EVENT_LOG_LINE_MAX];
    char stamp[32];
    char message[NX_EVENT_MESSAGE_MAX];
    struct timespec now;
    struct tm tm;
    nx_log_level level;
    ssize_t written;
    size_t len;

    if (log == NULL || event == NULL || log->fd < 0) {
        return false;
    }
    level = event_level(event);
    if (level < log->min_level) {
        return true;
    }
    if (log->unit[0] != '\0' && strcmp(log->unit, event->unit) != 0) {
        return true;
    }
    if (log->module[0] != '\0' && strcmp(log->module, event->module) != 0) {
        return true;
    }
    (void)clock_gettime(CLOCK_REALTIME, &now);
    if (gmtime_r(&now.tv_sec, &tm) == NULL ||
        strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &tm) == 0) {
        (void)snprintf(stamp, sizeof(stamp), "1970-01-01T00:00:00");
    }
    message[0] = '\0';
    append_sanitized(message, sizeof(message), event->message);
    (void)snprintf(line, sizeof(line),
                   "ts=%s.%03ldZ level=%s module=%s unit=%s type=%s old=%s new=%s phase=%s "
                   "result=%s pid=%d req=%llu msg=\"%s\"\n",
                   stamp, now.tv_nsec / 1000000L, nx_log_level_name(level),
                   event->module[0] == '\0' ? "-" : event->module,
                   event->unit[0] == '\0' ? "-" : event->unit,
                   nx_event_type_name(event->type), nx_service_state_name(event->old_state),
                   nx_service_state_name(event->new_state),
                   nx_service_phase_name(event->phase), nx_error_name(event->result), event->pid,
                   (unsigned long long)event->request_id, message);
    len = strlen(line);
    written = write(log->fd, line, len);
    if (written < 0 || (size_t)written != len) {
        log->dropped++;
        return false;
    }
    log->written++;
    return true;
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
