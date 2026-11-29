#include "nexora/service/event.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    nx_event events[NX_EVENT_QUEUE_MAX];
    size_t count;
    uint64_t dropped;
    uint64_t next_seq;
} model_queue;

static void check_event(const nx_event *actual, const nx_event *expected)
{
    if (actual->seq != expected->seq ||
        actual->timestamp_ms != expected->timestamp_ms ||
        actual->wall_ms != expected->wall_ms ||
        actual->request_id != expected->request_id ||
        actual->type != expected->type ||
        actual->old_state != expected->old_state ||
        actual->new_state != expected->new_state ||
        actual->pid != expected->pid ||
        strcmp(actual->unit, expected->unit) != 0 ||
        strcmp(actual->message, expected->message) != 0) {
        __builtin_trap();
    }
}

static void check_queue(const nx_event_bus *bus, const model_queue *model)
{
    nx_event event;
    size_t i;

    if (nx_event_bus_latest(bus) != model->next_seq - 1u ||
        nx_event_bus_dropped(bus) != model->dropped ||
        nx_event_bus_oldest(bus) !=
            (model->count == 0 ? 0u : model->events[0].seq)) {
        __builtin_trap();
    }
    if (nx_event_bus_peek(bus, &event) != (model->count != 0)) {
        __builtin_trap();
    }
    if (model->count != 0) {
        check_event(&event, &model->events[0]);
    }
    for (i = 0; i < model->count; i++) {
        if (!nx_event_bus_find(bus, model->events[i].seq, &event)) {
            __builtin_trap();
        }
        check_event(&event, &model->events[i]);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_event_bus bus;
    model_queue model;
    size_t i;

    if (size > 8192u) return 0;
    nx_event_bus_init(&bus);
    memset(&model, 0, sizeof(model));
    model.next_seq = 1;

    for (i = 0; i < size; i++) {
        uint8_t op = (uint8_t)(data[i] & 3u);
        nx_event event;

        if (op == 0u) {
            memset(&event, 0, sizeof(event));
            event.timestamp_ms = (uint64_t)i + 1u;
            event.wall_ms = (uint64_t)i + 1001u;
            event.request_id = ((uint64_t)data[i] << 32) | (uint64_t)i;
            event.type = (nx_event_type)(data[i] % 6u);
            event.old_state = (nx_service_state)(data[i] % 5u);
            event.new_state = (nx_service_state)((data[i] >> 3) % 5u);
            event.pid = (int)data[i];
            (void)snprintf(event.unit, sizeof(event.unit), "fuzz-%zu.service", i);
            (void)snprintf(event.message, sizeof(event.message), "event-%zu-%u", i,
                           (unsigned)data[i]);
            if (!nx_event_bus_publish(&bus, event)) __builtin_trap();
            event.seq = model.next_seq++;
            if (model.count == NX_EVENT_QUEUE_MAX) {
                memmove(&model.events[0], &model.events[1],
                        (NX_EVENT_QUEUE_MAX - 1u) * sizeof(model.events[0]));
                model.count--;
                model.dropped++;
            }
            model.events[model.count++] = event;
        } else if (op == 1u) {
            bool popped = nx_event_bus_pop(&bus, &event);
            if (popped != (model.count != 0)) __builtin_trap();
            if (popped) {
                check_event(&event, &model.events[0]);
                memmove(&model.events[0], &model.events[1],
                        (model.count - 1u) * sizeof(model.events[0]));
                model.count--;
            }
        } else if (op == 2u) {
            bool found = nx_event_bus_peek(&bus, &event);
            if (found != (model.count != 0)) __builtin_trap();
            if (found) check_event(&event, &model.events[0]);
        } else {
            uint64_t seq = model.next_seq > 1u
                               ? 1u + ((uint64_t)data[i] % (model.next_seq - 1u))
                               : 1u;
            size_t j;
            bool expected = false;
            for (j = 0; j < model.count; j++) {
                if (model.events[j].seq == seq) expected = true;
            }
            if (nx_event_bus_find(&bus, seq, &event) != expected) __builtin_trap();
            if (expected) {
                for (j = 0; j < model.count; j++) {
                    if (model.events[j].seq == seq) {
                        check_event(&event, &model.events[j]);
                        break;
                    }
                }
            }
        }
        check_queue(&bus, &model);
    }
    return 0;
}
