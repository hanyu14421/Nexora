#include "nexora/service/event.h"
#include "nexora/service/state.h"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * Byte-coded stateful operations against the production lifecycle record and
 * event ring: 0..4 transition, 5 set target, 6 publish, 7 consume.
 */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_lifecycle life;
    nx_event_bus bus;
    nx_service_state expected_state = NX_SERVICE_STOPPED;
    uint64_t expected_since = 0, now_ms = 1, last_popped_seq = 0;
    uint64_t last_published_seq = 0;
    nx_service_target expected_target = NX_TARGET_STOPPED;
    size_t i;

    nx_lifecycle_init(&life, expected_state, expected_since, "fuzz-init");
    nx_event_bus_init(&bus);
    for (i = 0; i < size; i++, now_ms++) {
        uint8_t op = (uint8_t)(data[i] & 7u);
        if (op <= 4u) {
            nx_service_state requested = (nx_service_state)op;
            bool allowed = nx_service_transition_allowed(expected_state, requested);
            bool accepted = nx_lifecycle_transition(&life, requested, now_ms,
                                                     "fuzz-transition");
            if (accepted != allowed) __builtin_trap();
            if (allowed) {
                expected_state = requested;
                expected_since = now_ms;
            }
            if (nx_lifecycle_state(&life) != expected_state ||
                nx_lifecycle_since(&life) != expected_since) __builtin_trap();
        } else if (op == 5u) {
            expected_target = (nx_service_target)((data[i] >> 3) % 3u);
            nx_lifecycle_set_target(&life, expected_target);
            if (nx_lifecycle_target(&life) != expected_target) __builtin_trap();
        } else if (op == 6u) {
            nx_event event;
            memset(&event, 0, sizeof(event));
            event.type = NX_EVENT_STATE;
            event.timestamp_ms = now_ms;
            event.old_state = expected_state;
            event.new_state = expected_state;
            (void)snprintf(event.unit, sizeof(event.unit), "fuzz.service");
            if (!nx_event_bus_publish(&bus, event)) __builtin_trap();
            last_published_seq = nx_event_bus_latest(&bus);
            if (last_published_seq == 0u) __builtin_trap();
        } else {
            nx_event event;
            if (nx_event_bus_pop(&bus, &event)) {
                if (event.seq == 0u || event.seq <= last_popped_seq ||
                    event.seq > last_published_seq) __builtin_trap();
                last_popped_seq = event.seq;
            }
        }
    }
    if (nx_lifecycle_state(&life) != expected_state ||
        nx_lifecycle_since(&life) != expected_since ||
        nx_lifecycle_target(&life) != expected_target ||
        nx_event_bus_latest(&bus) != last_published_seq) __builtin_trap();
    return 0;
}
