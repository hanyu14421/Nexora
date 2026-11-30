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
            rt->observed_active_seq = tr->seq;
            for (size_t k = 0; k < unit->trigger_count; k++) {
                if (unit->triggers[k].kind != NX_TIMER_TRIGGER_UNIT_ACTIVE ||
                    tr->seq <= rt->triggers[k].consumed_source_seq) {
                    continue;
                }
                schedule_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_ACTIVE, tr->at_ms,
                              mono_start, boot_now, mono_now);
                rt->triggers[k].source_seq = tr->seq;
                break;
            }
        } else if (tr->to == NX_SERVICE_STOPPED || tr->to == NX_SERVICE_FAILED) {
            bool real_run_exit = tr->from == NX_SERVICE_RUNNING;
            rt->observed_inactive_ms = tr->at_ms;
            rt->observed_inactive_seq = tr->seq;
            if (real_run_exit && rt->active_observed) {
                for (size_t k = 0; k < unit->trigger_count; k++) {
                    if (unit->triggers[k].kind != NX_TIMER_TRIGGER_UNIT_INACTIVE ||
                        tr->seq <= rt->triggers[k].consumed_source_seq) {
                        continue;
                    }
                    schedule_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_INACTIVE, tr->at_ms,
                                  mono_start, boot_now, mono_now);
                    rt->triggers[k].source_seq = tr->seq;
                    break;
                }
                rt->active_observed = false;
            }
        }
    }
}

static void schedule_observed_kind(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                   nx_timer_trigger_kind kind, uint64_t at_ms,
                                   uint64_t mono_start, uint64_t boot_now,
                                   uint64_t mono_now)
{
    size_t i;

    for (i = 0; i < unit->trigger_count; i++) {
        if (unit->triggers[i].kind == kind) {
            nx_timer_schedule_relative(unit, rt, i, mono_start, boot_now, mono_now,
                                       at_ms * 1000ULL);
        }
    }
}

static void reconcile_active(const nx_timer_unit *unit, nx_timer_runtime *rt,
                             const nx_service_observation *obs,
                             uint64_t mono_start, uint64_t boot_now, uint64_t mono_now)
{
    if (obs->last_active_seq <= rt->observed_active_seq) {
        return;
    }
    rt->observed_active_seq = obs->last_active_seq;
    rt->observed_active_ms = obs->last_active_ms;
    for (size_t k = 0; k < unit->trigger_count; k++) {
        if (unit->triggers[k].kind != NX_TIMER_TRIGGER_UNIT_ACTIVE ||
            obs->last_active_seq <= rt->triggers[k].consumed_source_seq) {
            continue;
        }
        schedule_observed_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_ACTIVE,
                               obs->last_active_ms, mono_start, boot_now, mono_now);
        rt->triggers[k].source_seq = obs->last_active_seq;
        break;
    }
}

static void reconcile_inactive(const nx_timer_unit *unit, nx_timer_runtime *rt,
                               const nx_service_observation *obs,
                               uint64_t mono_start, uint64_t boot_now, uint64_t mono_now)
{
    if (obs->last_inactive_seq <= rt->observed_inactive_seq) {
        return;
    }
    rt->observed_inactive_seq = obs->last_inactive_seq;
    rt->observed_inactive_ms = obs->last_inactive_ms;
    /* T2: only a recorded RUNNING->terminal edge may arm an inactive deadline.
     * A later STARTING->FAILED has a newer last_inactive_seq but is not a run
     * exit, and a snapshot with a newer last_active describes an active run
     * even after transition-ring loss. */
    if (obs->last_active_seq != 0 && obs->last_run_exit_seq != 0 &&
        obs->last_run_exit_seq == obs->last_inactive_seq) {
        for (size_t k = 0; k < unit->trigger_count; k++) {
            if (unit->triggers[k].kind != NX_TIMER_TRIGGER_UNIT_INACTIVE ||
                obs->last_inactive_seq <= rt->triggers[k].consumed_source_seq) {
                continue;
            }
            schedule_observed_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_INACTIVE,
                                   obs->last_inactive_ms, mono_start, boot_now, mono_now);
            rt->triggers[k].source_seq = obs->last_inactive_seq;
            break;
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
    bool new_incarnation;

    if (!nx_manager_service_observation(mgr, unit->service, &obs)) {
        /* A removed service must not leave deadlines from its old lifetime
         * armed. Preserve unrelated calendar/boot triggers. */
        for (i = 0; i < unit->trigger_count; i++) {
            if (unit->triggers[i].kind == NX_TIMER_TRIGGER_UNIT_ACTIVE ||
                unit->triggers[i].kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
                rt->triggers[i].scheduled = false;
            }
        }
        rt->have_service_state = false;
        rt->service_incarnation = 0;
        rt->transition_cursor = 0;
        rt->observed_active_ms = 0;
        rt->observed_inactive_ms = 0;
        rt->observed_active_seq = 0;
        rt->observed_inactive_seq = 0;
        rt->active_observed = false;
        return;
    }
    if (!rt->have_service_state) {
        rt->have_service_state = true;
        rt->service_incarnation = obs.incarnation;
        rt->transition_cursor = obs.transition_seq;
        rt->observed_active_ms = obs.last_active_ms;
        rt->observed_inactive_ms = obs.last_inactive_ms;
        rt->observed_active_seq = obs.last_active_seq;
        rt->observed_inactive_seq = obs.last_inactive_seq;
        rt->active_observed = obs.state == NX_SERVICE_RUNNING;
        return;
    }

    new_incarnation = rt->service_incarnation != obs.incarnation;
    if (new_incarnation) {
        /* A manager reload starts a new transition sequence space. Drop
         * schedules tied to the old service lifetime and replay the new
         * manager's retained history from sequence zero. */
        for (i = 0; i < unit->trigger_count; i++) {
            if (unit->triggers[i].kind == NX_TIMER_TRIGGER_UNIT_ACTIVE ||
                unit->triggers[i].kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
                rt->triggers[i].scheduled = false;
            }
        }
        rt->service_incarnation = obs.incarnation;
        rt->transition_cursor = 0;
        for (i = 0; i < unit->trigger_count; i++) {
            rt->triggers[i].source_seq = 0;
            rt->triggers[i].consumed_source_seq = 0;
        }
        rt->observed_active_ms = 0;
        rt->observed_inactive_ms = 0;
        rt->observed_active_seq = 0;
        rt->observed_inactive_seq = 0;
        rt->active_observed = false;
    }

    count = nx_manager_transitions_since(mgr, unit->service, rt->transition_cursor,
                                         transitions, NX_SERVICE_TRANSITION_LOG, &lost);
    nx_timer_apply_transitions(unit, rt, transitions, count, mono_start, boot_now, mono_now);
    if (count > 0) {
        rt->transition_cursor = transitions[count - 1].seq;
    }

    if (lost || new_incarnation) {
        /* Sequence numbers, not millisecond timestamps, define event order.
         * A latest event older than the newest consumed ring entry is only
         * historical context and must not be replayed after a newer event. */
        reconcile_active(unit, rt, &obs, mono_start, boot_now, mono_now);
        reconcile_inactive(unit, rt, &obs, mono_start, boot_now, mono_now);
        /* The most recent active/inactive event determines whether a
         * successful activation remains outstanding. Scheduling the two
         * event deadlines above must not change that final state. */
        rt->active_observed = obs.last_active_seq > obs.last_inactive_seq;
        rt->transition_cursor = obs.transition_seq;
    }

    /* T5: a Service stuck in STARTING is a Service-level stall. This is a
     * diagnostic only; Timer ownership and the activation request stay
     * untouched so the Manager remains the single authority for recovery. */
    if (obs.state == NX_SERVICE_STARTING) {
        if (rt->startup_stall_baseline_ms == 0) {
            rt->startup_stall_baseline_ms = mono_now;
        } else if (!rt->startup_stall_reported &&
                   mono_now >= rt->startup_stall_baseline_ms &&
                   mono_now - rt->startup_stall_baseline_ms >= NX_TIMER_STARTUP_STALL_MS) {
            rt->startup_stall_reported = true;
        }
    } else {
        rt->startup_stall_baseline_ms = 0;
        rt->startup_stall_reported = false;
    }
}
