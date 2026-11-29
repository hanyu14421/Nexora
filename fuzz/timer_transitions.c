#include "nexora/service/manager.h"
#include "nexora/timer/timer.h"
#include "timer-internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define NX_FUZZ_TRANSITION_MAX 512u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_timer_unit unit;
    nx_timer_runtime runtime;
    nx_service_transition transitions[NX_FUZZ_TRANSITION_MAX];
    nx_service_state state = NX_SERVICE_STOPPED;
    uint64_t expected_active_due = 0;
    uint64_t expected_inactive_due = 0;
    uint64_t expected_active_ms = 0;
    uint64_t expected_inactive_ms = 0;
    bool active_observed = false;
    bool active_scheduled = false;
    bool inactive_scheduled = false;
    size_t count = 0, i;

    if (size > NX_FUZZ_TRANSITION_MAX) return 0;
    memset(&unit, 0, sizeof(unit));
    memset(&runtime, 0, sizeof(runtime));
    unit.accuracy_us = 0;
    unit.trigger_count = 2;
    unit.triggers[0].kind = NX_TIMER_TRIGGER_UNIT_ACTIVE;
    unit.triggers[0].offset_us = 3000000ULL;
    unit.triggers[1].kind = NX_TIMER_TRIGGER_UNIT_INACTIVE;
    unit.triggers[1].offset_us = 5000000ULL;

    /* Generate only legal Manager transitions, but allow arbitrary runs of
     * transitions to occur before the Timer consumer gets its single poll. */
    for (i = 0; i < size; i++) {
        nx_service_state requested = (nx_service_state)(data[i] % 5u);
        if (nx_service_transition_allowed(state, requested)) {
            nx_service_transition *tr = &transitions[count];
            tr->seq = (uint64_t)count + 1u;
            tr->at_ms = ((uint64_t)count + 1u) * 10u;
            tr->from = state;
            tr->to = requested;
            state = requested;
            count++;
        }
    }

    for (i = 0; i < count; i++) {
        const nx_service_transition *tr = &transitions[i];
        if (tr->to == NX_SERVICE_RUNNING) {
            active_observed = true;
            active_scheduled = true;
            expected_active_ms = tr->at_ms;
            expected_active_due = tr->at_ms * 1000ULL + unit.triggers[0].offset_us;
        } else if (tr->to == NX_SERVICE_STOPPED || tr->to == NX_SERVICE_FAILED) {
            expected_inactive_ms = tr->at_ms;
            if (active_observed) {
                inactive_scheduled = true;
                expected_inactive_due =
                    tr->at_ms * 1000ULL + unit.triggers[1].offset_us;
                active_observed = false;
            }
        }
    }

    nx_timer_apply_transitions(&unit, &runtime, transitions, count,
                               0, 0, ((uint64_t)count + 2u) * 10000ULL);

    if (runtime.active_observed != active_observed ||
        runtime.observed_active_ms != expected_active_ms ||
        runtime.observed_inactive_ms != expected_inactive_ms ||
        runtime.triggers[0].scheduled != active_scheduled ||
        runtime.triggers[1].scheduled != inactive_scheduled) {
        __builtin_trap();
    }
    if ((active_scheduled && runtime.triggers[0].due != expected_active_due) ||
        (inactive_scheduled && runtime.triggers[1].due != expected_inactive_due)) {
        __builtin_trap();
    }
    return 0;
}
