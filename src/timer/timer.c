#define _GNU_SOURCE
#include "nexora/timer/timer.h"
#include "timer-internal.h"

/* Retry throttle for persistent calendar commits and start attempts. */
#define NX_TIMER_COMMIT_RETRY_US 1000000ULL

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <limits.h>
#include <unistd.h>

#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME CLOCK_MONOTONIC
#endif

#define NX_CLOCK_JUMP_SEC 2

nx_error nx_timers_start(nx_timers *timers, nx_manager *mgr)
{
    uint64_t mono_start;
    uint64_t mono_now;
    uint64_t boot_now;
    time_t wall_now;
    size_t i;

    if (timers == NULL || mgr == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (timers->started) {
        (void)snprintf(timers->last_error, sizeof(timers->last_error), "timers already started");
        return NX_ERR_CONFLICT;
    }
    /* A failed registration cleanup may leave a producer generation alive.
     * Starting again would overwrite its only local reference and leak the
     * Manager-side generation; require an explicit stop_with_manager first. */
    for (i = 0; i < timers->unit_count; i++) {
        if (timers->runtimes[i].producer_registered ||
            timers->runtimes[i].occurrence_token_valid ||
            timers->runtimes[i].commit_token_valid) {
            (void)snprintf(timers->last_error, sizeof(timers->last_error),
                           "timers retain a Manager identity from a failed start; "
                           "use stop_with_manager");
            return NX_ERR_CONFLICT;
        }
    }
    if (timers->unit_count > 0 && timers->state_dir_set) {
        if (nx_timer_state_dir_check(timers->state_dir) != 0) {
            (void)snprintf(timers->last_error, sizeof(timers->last_error),
                           "timer state directory is not trusted (symlink, owner or mode): %.180s",
                           timers->state_dir);
            return NX_ERR_IO;
        }
    }
    for (i = 0; i < timers->unit_count; i++) {
        const nx_timer_unit *u = &timers->units[i];
        size_t j;
        bool has_calendar = false;
        if (nx_manager_find_const(mgr, u->service) == NULL) {
            (void)snprintf(timers->last_error, sizeof(timers->last_error),
                           "timer '%s' refers to unknown service '%s'", u->name, u->service);
            return NX_ERR_NOT_FOUND;
        }
        if (u->persistent && !timers->state_dir_set) {
            (void)snprintf(timers->last_error, sizeof(timers->last_error),
                           "Persistent timer '%s' requires a state directory", u->name);
            return NX_ERR_INVALID_ARGUMENT;
        }
        for (j = 0; j < u->trigger_count; j++) {
            if (u->triggers[j].kind == NX_TIMER_TRIGGER_CALENDAR) {
                has_calendar = true;
            }
        }
        if (u->persistent && !has_calendar) {
            (void)snprintf(timers->last_error, sizeof(timers->last_error),
                           "Persistent timer '%s' requires OnCalendar", u->name);
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    mono_start = nx_timer_now_mono_us();
    mono_now = mono_start;
    boot_now = nx_timer_now_boot_us();
    wall_now = (time_t)(nx_timer_now_wall_us() / 1000000ULL);
    for (i = 0; i < timers->unit_count; i++) {
        nx_timer_unit *unit = &timers->units[i];
        nx_timer_runtime *rt = &timers->runtimes[i];
        nx_service_observation obs;
        nx_service_state state;
        size_t j;

        if (!nx_manager_service_observation(mgr, unit->service, &obs)) {
            (void)snprintf(timers->last_error, sizeof(timers->last_error),
                           "timer '%s' refers to unknown service '%s'", unit->name,
                           unit->service);
            return NX_ERR_NOT_FOUND;
        }
        state = obs.state;
        memset(rt, 0, sizeof(*rt));
        rt->have_service_state = true;
        rt->service_incarnation = obs.incarnation;
        rt->transition_cursor = obs.transition_seq;
        rt->observed_active_ms = obs.last_active_ms;
        rt->observed_inactive_ms = obs.last_inactive_ms;
        rt->observed_active_seq = obs.last_active_seq;
        rt->observed_inactive_seq = obs.last_inactive_seq;
        /* STOPPING still belongs to the observed run. Keep the watermark so
         * the later STOPPING -> STOPPED edge can arm OnUnitInactiveSec. */
        rt->active_observed = state == NX_SERVICE_RUNNING ||
                              obs.last_active_seq > obs.last_inactive_seq;
        if (unit->persistent) {
            int stamp_state = nx_timer_stamp_read(timers, unit, &rt->last_trigger_wall);
            if (stamp_state == NX_STAMP_INVALID) {
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "persistent stamp for '%s' is unreadable or malformed; "
                               "timer disabled", unit->name);
                rt->disabled = true;
                rt->persistence_degraded = true;
                continue;
            }
            rt->have_last_trigger = stamp_state == NX_STAMP_OK;
            if (rt->have_last_trigger &&
                nx_timer_stamp_is_future_too_far(rt->last_trigger_wall, wall_now)) {
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "persistent stamp for '%s' is more than %llu seconds "
                               "in the future; timer disabled", unit->name,
                               (unsigned long long)NX_TIMER_STAMP_FUTURE_SEC);
                rt->disabled = true;
                rt->persistence_degraded = true;
                continue;
            }
        }
        if (unit->randomized_delay_us > 0 && unit->fixed_random_delay) {
            rt->random_offset_us =
                nx_timer_hash_name(unit->name) % nx_timer_random_span(unit->randomized_delay_us);
        }
        rt->have_clock_baseline = true;
        rt->last_wall = wall_now;
        rt->last_mono = mono_now;
        rt->last_boot = boot_now;
        rt->last_tz_offset = nx_timer_local_tz_offset(wall_now);
        rt->last_tz_identity = 0;
        rt->last_tz_identity_valid = nx_timer_timezone_identity(&rt->last_tz_identity);
        for (j = 0; j < unit->trigger_count; j++) {
            nx_timer_trigger_kind kind = unit->triggers[j].kind;
            if (kind == NX_TIMER_TRIGGER_CALENDAR) {
                nx_timer_schedule_calendar(unit, rt, j, mono_now, wall_now);
            } else if (kind == NX_TIMER_TRIGGER_CLOCK_CHANGE ||
                       kind == NX_TIMER_TRIGGER_TIMEZONE_CHANGE) {
                rt->triggers[j].scheduled = false;
            } else if (kind == NX_TIMER_TRIGGER_UNIT_ACTIVE) {
                if (state == NX_SERVICE_RUNNING) {
                    nx_timer_schedule_relative(unit, rt, j, mono_start, boot_now, mono_now,
                                                   nx_timer_ms_to_us(obs.state_since_ms));
                }
            } else if (kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
                /* Preserve the initial STOPPED snapshot: it is the
                 * timer's first activation opportunity, not a completed run.
                 * FAILED (including a later failed restart) must not reuse an
                 * older run's inactive edge. */
                if ((state == NX_SERVICE_STOPPED && obs.last_active_seq == 0 &&
                     obs.last_inactive_seq == 0) ||
                    (nx_timer_state_is_inactive(state) && obs.last_run_exit_seq != 0 &&
                     obs.last_run_exit_seq == obs.last_inactive_seq)) {
                    nx_timer_schedule_relative(unit, rt, j, mono_start, boot_now, mono_now,
                                                   nx_timer_ms_to_us(obs.last_run_exit_ms));
                }
            } else {
                nx_timer_schedule_relative(unit, rt, j, mono_start, boot_now, mono_now, 0);
            }
        }
    }
    for (i = 0; i < timers->unit_count; i++) {
        nx_timer_unit *unit = &timers->units[i];
        nx_timer_runtime *rt = &timers->runtimes[i];
        nx_error reg_err;
        if (rt->disabled) {
            continue;
        }
        reg_err = nx_manager_register_timer_producer(mgr, unit->name,
                                                     &rt->producer);
        if (reg_err == NX_OK) {
            rt->producer_registered = true;
            continue;
        }
        (void)snprintf(timers->last_error, sizeof(timers->last_error),
                       "cannot register Timer producer for '%s': %s", unit->name,
                       nx_error_name(reg_err));
        {
            nx_timer_producer_ref refs[NX_TIMER_MAX];
            size_t count = 0;
            size_t k;
            for (k = 0; k < i; k++) {
                if (timers->runtimes[k].producer_registered) {
                    refs[count++] = timers->runtimes[k].producer;
                }
            }
            if (nx_manager_timer_producers_close(mgr, refs, count) == NX_OK) {
                memset(timers->runtimes, 0, sizeof(timers->runtimes));
            } else {
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "cannot register Timer producer for '%s'; cleanup of "
                               "previous producers also failed", unit->name);
            }
        }
        return reg_err;
    }
    timers->started = true;
    return NX_OK;
}

static bool earliest_due(nx_timers *timers, uint64_t now, size_t *index, size_t *trigger,
                         uint64_t *due)
{
    bool found = false;
    uint64_t best = UINT64_MAX;
    size_t i;

    for (i = 0; i < timers->unit_count; i++) {
        nx_timer_runtime *rt = &timers->runtimes[i];
        size_t j;
        if (rt->disabled) {
            continue;
        }
        for (j = 0; j < timers->units[i].trigger_count; j++) {
            nx_timer_trigger_kind kind = timers->units[i].triggers[j].kind;
            /* A pending persistent stamp owns the calendar cursor. Let other
             * trigger kinds run, but defer the next calendar occurrence until
             * that occurrence is durable instead of overwriting its commit. */
            if (kind == NX_TIMER_TRIGGER_CALENDAR && rt->commit_pending) {
                continue;
            }
            if (rt->triggers[j].scheduled && rt->triggers[j].due <= now &&
                rt->triggers[j].due < best) {
                best = rt->triggers[j].due;
                *index = i;
                *trigger = j;
                found = true;
            }
        }
    }
    if (found) {
        *due = best;
    }
    return found;
}

static void consume_trigger(nx_timers *timers, nx_timer_unit *unit, nx_timer_runtime *rt,
                            size_t idx, uint64_t now, time_t wall_now)
{
    nx_timer_trigger_runtime *slot = &rt->triggers[idx];

    slot->consumed_source_seq = slot->source_seq;
    slot->source_seq = 0;
    slot->scheduled = false;
    (void)timers;
    {
        /* Move this occurrence's request identity out of the shared
         * occurrence slot before clearing it. A second trigger may fire while
         * a persistent commit is still awaiting acceptance/stamp; that second
         * trigger must not overwrite the pending request. */
        nx_start_request_token fired_token = rt->occurrence_token;
        bool fired_token_valid = rt->occurrence_token_valid;

        rt->occurrence_token_valid = false;
        memset(&rt->occurrence_token, 0, sizeof(rt->occurrence_token));
        if (unit->persistent && unit->triggers[idx].kind == NX_TIMER_TRIGGER_CALENDAR &&
            !rt->commit_pending) {
            rt->commit_token = fired_token;
            rt->commit_token_valid = fired_token_valid;
            rt->commit_accepted = false;
            /* Advance the in-memory cursor before scheduling the next
             * occurrence. Otherwise the just-consumed missed occurrence is
             * still <= wall_now and is immediately queued again. The on-disk
             * cursor is committed separately, only after acceptance. */
            rt->commit_wall = nx_timer_wall_high_water(rt, wall_now);
            rt->commit_pending = true;
            rt->commit_retry_ms = nx_timer_add_delay(now, NX_TIMER_COMMIT_RETRY_US);
        } else if (!rt->commit_pending) {
            /* A non-persistent trigger must not leave an old acceptance flag
             * behind, but it must also not clear a pending persistent retry. */
            rt->commit_accepted = false;
        }
    }
    if (unit->triggers[idx].kind == NX_TIMER_TRIGGER_CALENDAR) {
        if (unit->persistent) {
            size_t j;
            /* The cursor is timer-wide: every calendar trigger still holding
             * a stale missed occurrence must be re-evaluated, not only the
             * trigger that happened to fire first. */
            for (j = 0; j < unit->trigger_count; j++) {
                if (unit->triggers[j].kind == NX_TIMER_TRIGGER_CALENDAR) {
                    nx_timer_schedule_calendar(unit, rt, j, now, wall_now);
                }
            }
        } else {
            nx_timer_schedule_calendar(unit, rt, idx, now, wall_now);
        }
    }
}

/* Persistent commit decision, separated from the poll loop so the accepted /
 * rejected start paths are directly testable. Returns 1 when the on-disk
 * cursor now matches the fired occurrence, 0 when it stays pending. */
int nx_timer_commit_after_start(nx_timers *timers, nx_timer_unit *unit, nx_timer_runtime *rt,
                                nx_error start_err, uint64_t now, time_t wall_now)
{
    time_t stamp_wall = nx_timer_wall_high_water(rt, wall_now);
    rt->commit_wall = stamp_wall;
    if (start_err == NX_OK && nx_timer_stamp_write(timers, unit, stamp_wall)) {
        rt->commit_pending = false;
        rt->persistence_degraded = false;
        rt->commit_token_valid = false;
        memset(&rt->commit_token, 0, sizeof(rt->commit_token));
        return 1;
    }
    /* Keep the occurrence pending: the on-disk cursor stays behind so a
     * restart (or the retry loop) can recover it. */
    rt->commit_pending = true;
    rt->commit_wall = stamp_wall;
    rt->commit_retry_ms = nx_timer_add_delay(now, NX_TIMER_COMMIT_RETRY_US);
    if (start_err == NX_OK) {
        rt->persistence_degraded = true;
        (void)snprintf(timers->last_error, sizeof(timers->last_error),
                       "cannot write persistent stamp for '%s'", unit->name);
    }
    return 0;
}

/* Submit one occurrence against an explicit token slot. The poll path uses the
 * runtime token; the persistent retry path uses commit_token so a second
 * trigger firing in between cannot overwrite the pending occurrence identity. */
static nx_error submit_occurrence(nx_timers *timers, nx_manager *mgr,
                                  nx_timer_unit *unit, nx_timer_runtime *rt,
                                  nx_start_request_token *token_slot,
                                  bool *token_valid,
                                  nx_start_disposition *disposition,
                                  bool synchronous)
{
    nx_timer_producer_ref producer = rt->producer;
    nx_start_request_token token = *token_slot;
    nx_start_request_result result;
    nx_error err;

    *disposition = NX_START_REJECTED;
    if (!rt->producer_registered) {
        (void)snprintf(timers->last_error, sizeof(timers->last_error),
                       "timer '%s' has no Manager producer generation", unit->name);
        return NX_ERR_CONFLICT;
    }
    if (!*token_valid) {
        memset(&token, 0, sizeof(token));
    }
    err = nx_manager_start_request(mgr, &producer, unit->service, NX_ACTIVATION_TIMER,
                                   &token, &result);
    if (err != NX_OK) {
        return err;
    }
    if (result.token.request_seq == 0) {
        /* Decline paths that never allocated a request must not leave a
         * zero token looking like a live Manager identity. An acceptance
         * disposition with a zero sequence is a protocol-integrity failure:
         * never let it write a Persistent stamp or advance accepted water. */
        *token_valid = false;
        memset(token_slot, 0, sizeof(*token_slot));
        if (result.disposition == NX_START_CREATED ||
            result.disposition == NX_START_ATTACHED_TO_JOB) {
            *disposition = NX_START_REJECTED;
            return NX_ERR_INTERNAL;
        }
    } else {
        *token_slot = result.token;
        *token_valid = true;
    }
    *disposition = result.disposition;
    if (result.disposition == NX_START_CREATED ||
        result.disposition == NX_START_ATTACHED_TO_JOB) {
        if (result.token.request_seq > rt->accepted_high_water) {
            rt->accepted_high_water = result.token.request_seq;
        }
        if (synchronous) {
            nx_timer_drive_manager_after_accept(mgr);
        }
        return result.error == NX_OK ? NX_OK : result.error;
    }
    if (result.token.request_seq > rt->pending_high_water) {
        rt->pending_high_water = result.token.request_seq;
    }
    if (result.disposition == NX_START_ALREADY_RUNNING_OTHER) {
        /* The target is already running through another activation source.
         * The occurrence is not accepted, but this is not a start failure. */
        return NX_OK;
    }
    return result.error == NX_OK ? NX_ERR_CONFLICT : result.error;
}

/* Commit pending persistent triggers: re-submit the start and only then write
 * the stamp. Retries are throttled to NX_TIMER_COMMIT_RETRY_US so a service
 * that keeps failing cannot spin the poll loop. */
static void retry_commit(nx_timers *timers, nx_manager *mgr, uint64_t now,
                         bool async_start)
{
    size_t i;

    (void)async_start;
    for (i = 0; i < timers->unit_count; i++) {
        nx_timer_unit *unit = &timers->units[i];
        nx_timer_runtime *rt = &timers->runtimes[i];
        nx_start_disposition disposition = NX_START_REJECTED;

        if (!rt->commit_pending || now < rt->commit_retry_ms) {
            continue;
        }
        if (rt->commit_accepted) {
            /* Stage C stamp-only retry: acceptance is already durable in the
             * request ledger; never submit a second Manager request. */
            if (nx_timer_stamp_write(timers, unit, rt->commit_wall)) {
                rt->commit_pending = false;
                rt->commit_accepted = false;
                rt->persistence_degraded = false;
                rt->commit_token_valid = false;
                memset(&rt->commit_token, 0, sizeof(rt->commit_token));
            } else {
                rt->commit_retry_ms = nx_timer_add_delay(now, NX_TIMER_COMMIT_RETRY_US);
                rt->persistence_degraded = true;
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "cannot write persistent stamp for '%s' (retrying)",
                               unit->name);
            }
            continue;
        }
        {
            nx_error err = submit_occurrence(timers, mgr, unit, rt,
                                             &rt->commit_token, &rt->commit_token_valid,
                                             &disposition, !async_start);
            if ((disposition == NX_START_CREATED ||
                 disposition == NX_START_ATTACHED_TO_JOB) && err == NX_OK) {
                rt->commit_accepted = true;
                if (nx_timer_stamp_write(timers, unit, rt->commit_wall)) {
                    rt->commit_pending = false;
                    rt->commit_accepted = false;
                    rt->persistence_degraded = false;
                    rt->commit_token_valid = false;
                    memset(&rt->commit_token, 0, sizeof(rt->commit_token));
                    continue;
                }
                rt->commit_retry_ms = nx_timer_add_delay(now, NX_TIMER_COMMIT_RETRY_US);
                rt->persistence_degraded = true;
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "cannot write persistent stamp for '%s' (retrying)",
                               unit->name);
                continue;
            }
            rt->commit_retry_ms = nx_timer_add_delay(now, NX_TIMER_COMMIT_RETRY_US);
            if (disposition == NX_START_ALREADY_RUNNING_OTHER) {
                /* Not a failure: another activation source already owns the
                 * run. Keep the occurrence pending and wait for that run to
                 * end; do not overwrite last_error with "Success". */
                continue;
            }
            (void)snprintf(timers->last_error, sizeof(timers->last_error),
                           "persistent timer '%s' start of '%s' was not accepted "
                           "(disposition %d, error %s); retrying",
                           unit->name, unit->service, (int)disposition,
                           nx_error_name(err));
        }
    }
}

static nx_error timers_poll_impl(nx_timers *timers, nx_manager *mgr, unsigned timeout_ms,
                                 nx_timer_event *event, bool async_start)
{
    uint64_t started_at;
    uint64_t deadline;
    uint64_t mono_start;
    uint64_t boot_now;
    size_t i;
    nx_error start_err = NX_OK;

    if (timers == NULL || mgr == NULL || event == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(event, 0, sizeof(*event));
    if (!timers->started) {
        (void)snprintf(timers->last_error, sizeof(timers->last_error), "timers are not started");
        return NX_ERR_INVALID_ARGUMENT;
    }
    started_at = nx_timer_now_mono_us();
    deadline = nx_timer_add_delay(started_at, nx_timer_ms_to_us((uint64_t)timeout_ms));
    mono_start = started_at;
    boot_now = nx_timer_now_boot_us();
    for (;;) {
        uint64_t now = nx_timer_now_mono_us();
        time_t wall_now = (time_t)(nx_timer_now_wall_us() / 1000000ULL);
        size_t index = 0;
        size_t trigger = 0;
        uint64_t due = 0;
        unsigned wait_ms;
        unsigned remaining_ms;
        retry_commit(timers, mgr, now, async_start);
        for (i = 0; i < timers->unit_count; i++) {
            nx_timer_unit *unit = &timers->units[i];
            nx_timer_runtime *rt = &timers->runtimes[i];
            uint64_t boot_now_current = nx_timer_now_boot_us();
            if (rt->disabled) {
                continue;
            }
            nx_timer_observe_service(mgr, unit, rt, mono_start, boot_now, now);
            nx_timer_detect_clock_changes_with_boot(unit, rt, now, boot_now_current, wall_now);
        }
        if (earliest_due(timers, now, &index, &trigger, &due)) {
            nx_timer_unit *unit = &timers->units[index];
            nx_timer_runtime *rt = &timers->runtimes[index];
            nx_timer_trigger_kind kind = unit->triggers[trigger].kind;
            (void)snprintf(event->service, sizeof(event->service), "%s", unit->service);
            consume_trigger(timers, unit, rt, trigger, now, wall_now);
            event->due = true;
            {
                nx_start_disposition disposition = NX_START_REJECTED;
                bool accepted;

                start_err = submit_occurrence(timers, mgr, unit, rt,
                                              &rt->occurrence_token,
                                              &rt->occurrence_token_valid,
                                              &disposition, !async_start);
                if (kind == NX_TIMER_TRIGGER_CALENDAR && unit->persistent) {
                    /* The persistent commit ledger owns this occurrence until
                     * the stamp is durable. Move the freshly returned token
                     * there before another trigger can reuse the shared slot. */
                    rt->commit_token = rt->occurrence_token;
                    rt->commit_token_valid = rt->occurrence_token_valid;
                    rt->occurrence_token_valid = false;
                    memset(&rt->occurrence_token, 0, sizeof(rt->occurrence_token));
                }
                (void)async_start;
                accepted = disposition == NX_START_CREATED ||
                           disposition == NX_START_ATTACHED_TO_JOB;
                event->error = start_err;
                if (accepted) {
                    if (kind == NX_TIMER_TRIGGER_CALENDAR && unit->persistent) {
                        rt->commit_accepted = true;
                        if (nx_timer_commit_after_start(timers, unit, rt, NX_OK,
                                                        now, wall_now) == 1) {
                            rt->commit_accepted = false;
                        }
                    }
                    return NX_OK;
                }
                if (kind == NX_TIMER_TRIGGER_CALENDAR && unit->persistent) {
                    rt->commit_accepted = false;
                    rt->commit_pending = true;
                    /* Never let a retry move the durable stamp backwards after
                     * a wall-clock rollback. */
                    rt->commit_wall = nx_timer_wall_high_water(rt, wall_now);
                    rt->commit_retry_ms = nx_timer_add_delay(now, NX_TIMER_COMMIT_RETRY_US);
                }
                if (start_err != NX_OK) {
                    (void)snprintf(timers->last_error, sizeof(timers->last_error),
                                   "timer '%s' could not start '%s': %s", unit->name,
                                   unit->service, nx_error_name(start_err));
                }
                return NX_OK;
            }
        }
        if (timeout_ms == 0 || now >= deadline) {
            return NX_OK;
        }
        {
            uint64_t remain = (deadline - now) / 1000ULL;
            remaining_ms = remain > UINT_MAX ? UINT_MAX : (unsigned)remain;
        }
        if (remaining_ms == 0) {
            remaining_ms = 1;
        }
        wait_ms = nx_timers_next_delay_ms(timers, remaining_ms);
        if (wait_ms == 0) {
            wait_ms = 1;
        }
        /* poll(2) takes an int millisecond timeout. Clamping is required:
         * casting an unsigned value above INT_MAX would produce a negative
         * timeout, which poll interprets as an infinite wait and would stall
         * the Timer loop past its own deadline. */
        if (wait_ms > (unsigned)INT_MAX) {
            wait_ms = (unsigned)INT_MAX;
        }
        (void)poll(NULL, 0, (int)wait_ms);
    }
}

nx_error nx_timers_poll(nx_timers *timers, nx_manager *mgr, unsigned timeout_ms,
                        nx_timer_event *event)
{ return timers_poll_impl(timers, mgr, timeout_ms, event, false); }
nx_error nx_timers_poll_async(nx_timers *timers, nx_manager *mgr, unsigned timeout_ms, nx_timer_event *event)
{ return timers_poll_impl(timers, mgr, timeout_ms, event, true); }
