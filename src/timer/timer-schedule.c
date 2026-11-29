#define _POSIX_C_SOURCE 200809L

#include <stdint.h>

#include "nexora/timer/timer.h"
#include "timer-internal.h"

static uint64_t schedule_add_delay(uint64_t base, uint64_t delay)
{
    if (delay > UINT64_MAX - base) {
        return UINT64_MAX / 2;
    }
    return base + delay;
}

void nx_timer_schedule_relative(const nx_timer_unit *unit, nx_timer_runtime *rt, size_t idx,
                                uint64_t mono_start, uint64_t boot_now, uint64_t mono_now,
                                uint64_t state_since_us)
{
    nx_timer_trigger_runtime *slot = &rt->triggers[idx];
    nx_timer_trigger_kind kind = unit->triggers[idx].kind;
    uint64_t base = mono_now;

    if (kind == NX_TIMER_TRIGGER_BOOT) {
        uint64_t off = unit->triggers[idx].offset_us;
        base = schedule_add_delay(mono_now, off > boot_now ? off - boot_now : 0);
    } else if (kind == NX_TIMER_TRIGGER_STARTUP || kind == NX_TIMER_TRIGGER_ACTIVE) {
        base = schedule_add_delay(mono_start, unit->triggers[idx].offset_us);
    } else if (kind == NX_TIMER_TRIGGER_UNIT_ACTIVE ||
               kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
        /* These are relative to the service's actual entry into RUNNING or
         * inactive state, not to timer start and not to now. A timer that
         * starts while the service is already RUNNING must account for the
         * time it has already been active, and later polls must not drift. */
        base = state_since_us != 0 && state_since_us <= mono_now ? state_since_us : mono_now;
        base = schedule_add_delay(base, unit->triggers[idx].offset_us);
    } else {
        base = schedule_add_delay(mono_now, unit->triggers[idx].offset_us);
    }
    slot->scheduled = true;
    slot->calendar = false;
    slot->due = nx_timer_trigger_due(base, unit, rt);
}
