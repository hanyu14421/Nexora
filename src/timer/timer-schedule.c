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

static void schedule_kind(const nx_timer_unit *unit, nx_timer_runtime *rt,
                          nx_timer_trigger_kind kind, uint64_t base_ms,
                          uint64_t mono_start, uint64_t boot_now, uint64_t mono_now)
{
    size_t i;

    for (i = 0; i < unit->trigger_count; i++) {
        if (unit->triggers[i].kind != kind) {
            continue;
        }
        nx_timer_schedule_relative(unit, rt, i, mono_start, boot_now, mono_now,
                                   base_ms * 1000ULL);
    }
}

/* Consume manager transitions in sequence order. A RUNNING entry is real
 * activation, regardless of whether a poll sampled the state in between; an
 * inactive entry only arms OnUnitInactiveSec when an activation was observed
 * since the previous inactive entry. STARTING -> FAILED therefore never
 * masquerades as "ran and exited". */
void nx_timer_apply_transitions(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                const nx_service_transition *transitions, size_t count,
                                uint64_t mono_start, uint64_t boot_now, uint64_t mono_now)
{
    size_t i;

    for (i = 0; i < count; i++) {
        const nx_service_transition *tr = &transitions[i];
        if (tr->to == NX_SERVICE_RUNNING) {
            rt->active_observed = true;
            rt->observed_active_ms = tr->at_ms;
            schedule_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_ACTIVE, tr->at_ms,
                          mono_start, boot_now, mono_now);
        } else if (tr->to == NX_SERVICE_STOPPED || tr->to == NX_SERVICE_FAILED) {
            rt->observed_inactive_ms = tr->at_ms;
            if (rt->active_observed) {
                schedule_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_INACTIVE, tr->at_ms,
                              mono_start, boot_now, mono_now);
                rt->active_observed = false;
            }
        }
    }
}

void nx_timer_observe_service(const nx_manager *mgr, const nx_timer_unit *unit,
                            nx_timer_runtime *rt, uint64_t mono_start,
                            uint64_t boot_now, uint64_t mono_now)
{
    nx_service_observation obs;
    nx_service_transition transitions[NX_SERVICE_TRANSITION_LOG];
    size_t count = 0;
    size_t i;
    bool lost = false;

    if (!nx_manager_service_observation(mgr, unit->service, &obs)) {
        return;
    }
    if (!rt->have_service_state) {
        rt->have_service_state = true;
        rt->transition_cursor = obs.transition_seq;
        rt->observed_active_ms = obs.last_active_ms;
        rt->observed_inactive_ms = obs.last_inactive_ms;
        rt->active_observed = obs.state == NX_SERVICE_RUNNING;
        return;
    }
    count = nx_manager_transitions_since(mgr, unit->service, rt->transition_cursor,
                                         transitions, NX_SERVICE_TRANSITION_LOG, &lost);
    nx_timer_apply_transitions(unit, rt, transitions, count, mono_start, boot_now, mono_now);
    if (count > 0) {
        rt->transition_cursor = transitions[count - 1].seq;
    }
    if (lost) {
        /* The ring dropped at least one transition the poll did not consume.
         * Reconcile from the latest full timestamps instead of silently
         * assuming nothing happened. */
        if (obs.last_active_ms != rt->observed_active_ms) {
            rt->observed_active_ms = obs.last_active_ms;
            rt->active_observed = true;
            for (i = 0; i < unit->trigger_count; i++) {
                if (unit->triggers[i].kind == NX_TIMER_TRIGGER_UNIT_ACTIVE) {
                    nx_timer_schedule_relative(unit, rt, i, mono_start, boot_now, mono_now,
                                               obs.last_active_ms * 1000ULL);
                }
            }
        }
        if (obs.last_inactive_ms != rt->observed_inactive_ms) {
            rt->observed_inactive_ms = obs.last_inactive_ms;
            if (rt->active_observed) {
                for (i = 0; i < unit->trigger_count; i++) {
                    if (unit->triggers[i].kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
                        nx_timer_schedule_relative(unit, rt, i, mono_start, boot_now, mono_now,
                                                   obs.last_inactive_ms * 1000ULL);
                    }
                }
                rt->active_observed = false;
            }
        }
    }
}
