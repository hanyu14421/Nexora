#define _POSIX_C_SOURCE 200809L

#include <stdint.h>

#include "nexora/timer/timer.h"
#include "timer-internal.h"

void nx_timer_drive_manager_after_accept(nx_manager *mgr)
{
    uint64_t deadline = nx_timer_add_delay(nx_timer_now_mono_us(), 1000000ULL);

    /* Preserve the synchronous nx_timers_poll contract: the caller observes
     * STARTING/RUNNING and transition-log effects before the poll returns.
     * The async variant intentionally skips this. */
    while (nx_manager_job_count(mgr) > 0 && nx_timer_now_mono_us() < deadline) {
        (void)nx_manager_poll(mgr, 1);
    }
}

static uint64_t schedule_add_delay(uint64_t base, uint64_t delay)
{
    if (delay > UINT64_MAX - base) {
        return UINT64_MAX;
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

/* Arm every still-unconsumed trigger of the given kind and stamp its source
 * sequence. Multiple OnUnitActiveSec/OnUnitInactiveSec entries share one
 * transition but each has its own consumed watermark; a slot already consumed
 * for this sequence must not be re-armed by a replayed transition. */
static size_t schedule_kind(const nx_timer_unit *unit, nx_timer_runtime *rt,
                            nx_timer_trigger_kind kind, uint64_t source_seq,
                            uint64_t base_ms, uint64_t mono_start,
                            uint64_t boot_now, uint64_t mono_now)
{
    size_t i;
    size_t count = 0;

    for (i = 0; i < unit->trigger_count; i++) {
        if (unit->triggers[i].kind != kind ||
            source_seq <= rt->triggers[i].consumed_source_seq) {
            continue;
        }
        nx_timer_schedule_relative(unit, rt, i, mono_start, boot_now, mono_now,
                                   nx_timer_ms_to_us(base_ms));
        rt->triggers[i].source_seq = source_seq;
        count++;
    }
    return count;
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
            (void)schedule_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_ACTIVE, tr->seq,
                                tr->at_ms, mono_start, boot_now, mono_now);
        } else if (tr->to == NX_SERVICE_STOPPED || tr->to == NX_SERVICE_FAILED) {
            /* A normal stop is usually RUNNING -> STOPPING -> STOPPED; the
             * terminal edge therefore comes from STOPPING, not RUNNING. Use
             * the observed RUNNING watermark to distinguish that from a
             * STARTING -> FAILED attempt that never ran. */
            bool real_run_exit = tr->from == NX_SERVICE_RUNNING ||
                                 tr->from == NX_SERVICE_STOPPING;
            rt->observed_inactive_ms = tr->at_ms;
            rt->observed_inactive_seq = tr->seq;
            if (real_run_exit && rt->active_observed) {
                (void)schedule_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_INACTIVE, tr->seq,
                                    tr->at_ms, mono_start, boot_now, mono_now);
                rt->active_observed = false;
            }
        }
    }
}

static size_t schedule_observed_kind(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                     nx_timer_trigger_kind kind, uint64_t source_seq,
                                     uint64_t at_ms, uint64_t mono_start,
                                     uint64_t boot_now, uint64_t mono_now)
{
    size_t i;
    size_t count = 0;

    for (i = 0; i < unit->trigger_count; i++) {
        if (unit->triggers[i].kind != kind ||
            source_seq <= rt->triggers[i].consumed_source_seq) {
            continue;
        }
        nx_timer_schedule_relative(unit, rt, i, mono_start, boot_now, mono_now,
                                   nx_timer_ms_to_us(at_ms));
        rt->triggers[i].source_seq = source_seq;
        count++;
    }
    return count;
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
    (void)schedule_observed_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_ACTIVE,
                                 obs->last_active_seq, obs->last_active_ms,
                                 mono_start, boot_now, mono_now);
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
        (void)schedule_observed_kind(unit, rt, NX_TIMER_TRIGGER_UNIT_INACTIVE,
                                     obs->last_inactive_seq, obs->last_inactive_ms,
                                     mono_start, boot_now, mono_now);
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
        rt->startup_stall_baseline_ms = 0;
        rt->startup_stall_incarnation = 0;
        rt->startup_stall_baseline_valid = false;
        rt->startup_stall_reported = false;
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
        /* An initial snapshot may catch a service in STOPPING. It still
         * represents an outstanding run, so the terminal edge must be treated
         * as a run exit rather than a never-started attempt. */
        rt->active_observed = obs.state == NX_SERVICE_RUNNING ||
                              obs.last_active_seq > obs.last_inactive_seq;
        /* A service that was previously missing (or a fresh runtime without a
         * snapshot) already has state but no transition to replay. Re-derive
         * the unit-relative deadlines from the observation, exactly as the
         * initial start snapshot does; otherwise a recovered RUNNING service
         * would never arm OnUnitActiveSec until its next transition. */
        for (i = 0; i < unit->trigger_count; i++) {
            nx_timer_trigger_kind kind = unit->triggers[i].kind;
            if (kind == NX_TIMER_TRIGGER_UNIT_ACTIVE && obs.state == NX_SERVICE_RUNNING) {
                nx_timer_schedule_relative(unit, rt, i, mono_start, boot_now, mono_now,
                                           nx_timer_ms_to_us(obs.state_since_ms));
            } else if (kind == NX_TIMER_TRIGGER_UNIT_INACTIVE &&
                       ((obs.state == NX_SERVICE_STOPPED && obs.last_active_seq == 0 &&
                         obs.last_inactive_seq == 0) ||
                        (nx_timer_state_is_inactive(obs.state) && obs.last_run_exit_seq != 0 &&
                         obs.last_run_exit_seq == obs.last_inactive_seq))) {
                nx_timer_schedule_relative(unit, rt, i, mono_start, boot_now, mono_now,
                                           nx_timer_ms_to_us(obs.last_run_exit_ms));
            }
        }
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
        rt->startup_stall_baseline_ms = 0;
        rt->startup_stall_incarnation = 0;
        rt->startup_stall_baseline_valid = false;
        rt->startup_stall_reported = false;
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
     * untouched so the Manager remains the single authority for recovery.
     *
     * state_since_ms is the Manager's monotonic baseline for this STARTING
     * round. Zero or a future value means the baseline is unusable; it must
     * not start or preserve a stall clock. A changed baseline or Manager
     * incarnation starts a new round, so an old watchdog cannot leak into a
     * later start. */
    {
        uint64_t now_ms = mono_now / 1000ULL;

        if (obs.state == NX_SERVICE_STARTING &&
            obs.state_since_ms != 0 && obs.state_since_ms <= now_ms) {
            if (!rt->startup_stall_baseline_valid ||
                rt->startup_stall_baseline_ms != obs.state_since_ms ||
                rt->startup_stall_incarnation != rt->service_incarnation) {
                rt->startup_stall_baseline_ms = obs.state_since_ms;
                rt->startup_stall_incarnation = rt->service_incarnation;
                rt->startup_stall_baseline_valid = true;
                rt->startup_stall_reported = false;
            }
            if (!rt->startup_stall_reported &&
                now_ms - rt->startup_stall_baseline_ms >= NX_TIMER_STARTUP_STALL_MS) {
                rt->startup_stall_reported = true;
            }
        } else {
            rt->startup_stall_baseline_ms = 0;
            rt->startup_stall_incarnation = 0;
            rt->startup_stall_baseline_valid = false;
            rt->startup_stall_reported = false;
        }
    }
}

unsigned nx_timers_next_delay_ms(const nx_timers *timers, unsigned cap_ms)
{
    uint64_t now;
    uint64_t next = UINT64_MAX;
    uint64_t delay;
    size_t i;

    if (timers == NULL || !timers->started) {
        return cap_ms;
    }
    now = nx_timer_now_mono_us();
    for (i = 0; i < timers->unit_count; i++) {
        const nx_timer_runtime *rt = &timers->runtimes[i];
        size_t j;
        if (rt->disabled) {
            continue;
        }
        for (j = 0; j < timers->units[i].trigger_count; j++) {
            if (timers->units[i].triggers[j].kind == NX_TIMER_TRIGGER_CALENDAR &&
                rt->commit_pending) {
                continue;
            }
            if (rt->triggers[j].scheduled && rt->triggers[j].due < next) {
                next = rt->triggers[j].due;
            }
        }
    }
    for (i = 0; i < timers->unit_count; i++) {
        const nx_timer_runtime *rt = &timers->runtimes[i];
        if (!rt->disabled && rt->commit_pending && rt->commit_retry_ms < next) {
            next = rt->commit_retry_ms;
        }
    }
    if (next == UINT64_MAX) {
        /* No scheduled trigger or pending commit: sleep for the caller's
         * full cap instead of waking immediately. */
        return cap_ms;
    }
    if (next <= now) {
        return 0;
    }
    delay = (next - now) / 1000ULL;
    if (delay > cap_ms) {
        return cap_ms;
    }
    return (unsigned)delay;
}
