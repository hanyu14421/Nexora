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
#include <unistd.h>

#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME CLOCK_MONOTONIC
#endif

#define NX_CLOCK_JUMP_SEC 2

static uint64_t clock_us(clockid_t id)
{
    struct timespec ts;

    if (clock_gettime(id, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}
static uint64_t now_mono_us(void)
{
    return clock_us(CLOCK_MONOTONIC);
}
static uint64_t now_boot_us(void)
{
    return clock_us(CLOCK_BOOTTIME);
}
static uint64_t now_wall_us(void)
{
    return (uint64_t)time(NULL) * 1000000ULL;
}
static uint64_t add_delay(uint64_t base, uint64_t delay)
{
    if (delay > UINT64_MAX - base) {
        return UINT64_MAX / 2;
    }
    return base + delay;
}

static uint64_t round_accuracy(uint64_t due, uint64_t accuracy)
{
    if (accuracy == 0 || due == 0) {
        return due;
    }
    if (due > UINT64_MAX - accuracy) {
        return due;
    }
    return ((due + accuracy - 1) / accuracy) * accuracy;
}

static bool state_is_inactive(nx_service_state state)
{
    return state == NX_SERVICE_STOPPED || state == NX_SERVICE_FAILED;
}

static uint64_t hash_name(const char *name)
{
    uint64_t h = 1469598103934665603ULL;

    while (*name != '\0') {
        h ^= (uint64_t)(unsigned char)*name++;
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t next_random(void)
{
    static uint64_t state = 0;

    if (state == 0) {
        state = clock_us(CLOCK_MONOTONIC) ^ ((uint64_t)getpid() << 32) ^ 0x9e3779b97f4a7c15ULL;
        if (state == 0) {
            state = 1;
        }
    }
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

static uint64_t random_span(uint64_t max) { return max == UINT64_MAX ? UINT64_MAX : max + 1; }

static uint64_t random_offset(const nx_timer_unit *unit, nx_timer_runtime *rt)
{
    if (unit->randomized_delay_us == 0) return 0;
    if (unit->fixed_random_delay) return rt->random_offset_us;
    return next_random() % random_span(unit->randomized_delay_us);
}

static uint64_t trigger_due(uint64_t base, const nx_timer_unit *unit, nx_timer_runtime *rt)
{
    return round_accuracy(add_delay(base, random_offset(unit, rt)), unit->accuracy_us);
}

static void schedule_calendar(const nx_timer_unit *unit, nx_timer_runtime *rt, size_t idx,
                              uint64_t mono_now, time_t wall_now)
{
    nx_timer_trigger_runtime *slot = &rt->triggers[idx];
    const nx_calendar *cal = &unit->triggers[idx].calendar;
    time_t next = nx_calendar_next(cal, wall_now);

    slot->scheduled = false;
    slot->calendar = true;
    if (unit->persistent && rt->have_last_trigger) {
        time_t missed = nx_calendar_next(cal, rt->last_trigger_wall);
        if (missed != (time_t)-1 && missed <= wall_now) {
            slot->scheduled = true;
            slot->calendar_wall = missed;
            slot->due = trigger_due(mono_now, unit, rt);
            return;
        }
    }
    if (next == (time_t)-1) {
        rt->elapsed = true;
        return;
    }
    slot->calendar_wall = next;
    slot->scheduled = true;
    slot->due = trigger_due(add_delay(mono_now, (uint64_t)(next - wall_now) * 1000000ULL), unit,
                            rt);
}

static void schedule_relative(const nx_timer_unit *unit, nx_timer_runtime *rt, size_t idx,
                              uint64_t mono_start, uint64_t boot_now, uint64_t mono_now)
{
    nx_timer_trigger_runtime *slot = &rt->triggers[idx];
    nx_timer_trigger_kind kind = unit->triggers[idx].kind;
    uint64_t base = mono_now;

    if (kind == NX_TIMER_TRIGGER_BOOT) {
        uint64_t off = unit->triggers[idx].offset_us;
        base = add_delay(mono_now, off > boot_now ? off - boot_now : 0);
    } else if (kind == NX_TIMER_TRIGGER_STARTUP || kind == NX_TIMER_TRIGGER_ACTIVE) {
        base = add_delay(mono_start, unit->triggers[idx].offset_us);
    } else {
        base = add_delay(mono_now, unit->triggers[idx].offset_us);
    }
    slot->scheduled = true;
    slot->calendar = false;
    slot->due = trigger_due(base, unit, rt);
}


static void detect_clock_changes(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                 uint64_t mono_now, time_t wall_now)
{
    long off = nx_timer_local_tz_offset(wall_now);
    uint64_t tz_id = 0;
    bool tz_ok = nx_timer_timezone_identity(&tz_id);
    size_t i;

    if (!rt->have_clock_baseline) {
        rt->have_clock_baseline = true;
        rt->last_wall = wall_now;
        rt->last_mono = mono_now;
        rt->last_tz_offset = off;
        rt->last_tz_identity = tz_ok ? tz_id : 0;
        rt->last_tz_identity_valid = tz_ok;
        return;
    }
    {
        int64_t wall_delta = (int64_t)wall_now - (int64_t)rt->last_wall;
        int64_t mono_delta = (int64_t)((mono_now - rt->last_mono) / 1000000ULL);
        int64_t diff = wall_delta - mono_delta;
        if (diff < 0) {
            diff = -diff;
        }
        if (diff > NX_CLOCK_JUMP_SEC) {
            for (i = 0; i < unit->trigger_count; i++) {
                if (unit->triggers[i].kind == NX_TIMER_TRIGGER_CLOCK_CHANGE) {
                    rt->triggers[i].scheduled = true;
                    rt->triggers[i].due = mono_now;
                    rt->triggers[i].calendar = false;
                }
            }
        }
    }
    if (off != rt->last_tz_offset ||
        (tz_ok && rt->last_tz_identity_valid && tz_id != rt->last_tz_identity)) {
        for (i = 0; i < unit->trigger_count; i++) {
            if (unit->triggers[i].kind == NX_TIMER_TRIGGER_TIMEZONE_CHANGE) {
                rt->triggers[i].scheduled = true;
                rt->triggers[i].due = mono_now;
                rt->triggers[i].calendar = false;
            }
        }
    }
    rt->last_wall = wall_now;
    rt->last_mono = mono_now;
    rt->last_tz_offset = off;
    if (tz_ok) {
        rt->last_tz_identity = tz_id;
        rt->last_tz_identity_valid = true;
    }
}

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
    mono_start = now_mono_us();
    mono_now = mono_start;
    boot_now = now_boot_us();
    wall_now = (time_t)(now_wall_us() / 1000000ULL);
    for (i = 0; i < timers->unit_count; i++) {
        nx_timer_unit *unit = &timers->units[i];
        nx_timer_runtime *rt = &timers->runtimes[i];
        nx_service_state state = nx_manager_state(mgr, unit->service);
        size_t j;

        memset(rt, 0, sizeof(*rt));
        rt->last_state = state;
        rt->have_service_state = true;
        if (unit->persistent) {
            int stamp_state = nx_timer_stamp_read(timers, unit, &rt->last_trigger_wall);
            if (stamp_state == NX_STAMP_INVALID) {
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "persistent stamp for '%s' is unreadable or malformed",
                               unit->name);
                return NX_ERR_IO;
            }
            rt->have_last_trigger = stamp_state == NX_STAMP_OK;
        }
        if (unit->randomized_delay_us > 0 && unit->fixed_random_delay) {
            rt->random_offset_us =
                hash_name(unit->name) % random_span(unit->randomized_delay_us);
        }
        rt->have_clock_baseline = true;
        rt->last_wall = wall_now;
        rt->last_mono = mono_now;
        rt->last_tz_offset = nx_timer_local_tz_offset(wall_now);
        rt->last_tz_identity = 0;
        rt->last_tz_identity_valid = nx_timer_timezone_identity(&rt->last_tz_identity);
        for (j = 0; j < unit->trigger_count; j++) {
            nx_timer_trigger_kind kind = unit->triggers[j].kind;
            if (kind == NX_TIMER_TRIGGER_CALENDAR) {
                schedule_calendar(unit, rt, j, mono_now, wall_now);
            } else if (kind == NX_TIMER_TRIGGER_CLOCK_CHANGE ||
                       kind == NX_TIMER_TRIGGER_TIMEZONE_CHANGE) {
                rt->triggers[j].scheduled = false;
            } else if (kind == NX_TIMER_TRIGGER_UNIT_ACTIVE) {
                if (state == NX_SERVICE_RUNNING) {
                    schedule_relative(unit, rt, j, mono_start, boot_now, mono_now);
                }
            } else if (kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
                if (state_is_inactive(state)) {
                    schedule_relative(unit, rt, j, mono_start, boot_now, mono_now);
                }
            } else {
                schedule_relative(unit, rt, j, mono_start, boot_now, mono_now);
            }
        }
    }
    timers->started = true;
    return NX_OK;
}

static void observe_service(const nx_timer_unit *unit, nx_timer_runtime *rt,
                            nx_service_state state, uint64_t mono_start, uint64_t boot_now,
                            uint64_t mono_now)
{
    size_t i;

    if (!rt->have_service_state) {
        rt->have_service_state = true;
        rt->last_state = state;
        return;
    }
    if (state == NX_SERVICE_RUNNING && rt->last_state != NX_SERVICE_RUNNING) {
        for (i = 0; i < unit->trigger_count; i++) {
            if (unit->triggers[i].kind == NX_TIMER_TRIGGER_UNIT_ACTIVE) {
                schedule_relative(unit, rt, i, mono_start, boot_now, mono_now);
            }
        }
    }
    if (state_is_inactive(state) && !state_is_inactive(rt->last_state)) {
        for (i = 0; i < unit->trigger_count; i++) {
            if (unit->triggers[i].kind == NX_TIMER_TRIGGER_UNIT_INACTIVE) {
                schedule_relative(unit, rt, i, mono_start, boot_now, mono_now);
            }
        }
    }
    rt->last_state = state;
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
        for (j = 0; j < timers->units[i].trigger_count; j++) {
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

    slot->scheduled = false;
    (void)timers;
    if (unit->persistent && unit->triggers[idx].kind == NX_TIMER_TRIGGER_CALENDAR) {
        /* Advance the in-memory cursor before scheduling the next occurrence.
         * Otherwise the just-consumed missed occurrence is still <= wall_now
         * and is immediately queued again. The on-disk cursor is committed
         * separately, only after the start request is accepted. */
        rt->last_trigger_wall = wall_now;
        rt->have_last_trigger = true;
        rt->commit_wall = wall_now;
        rt->commit_pending = true;
        rt->commit_retry_ms = now + NX_TIMER_COMMIT_RETRY_US;
    }
    if (unit->triggers[idx].kind == NX_TIMER_TRIGGER_CALENDAR) {
        if (unit->persistent) {
            size_t j;
            /* The cursor is timer-wide: every calendar trigger still holding
             * a stale missed occurrence must be re-evaluated, not only the
             * trigger that happened to fire first. */
            for (j = 0; j < unit->trigger_count; j++) {
                if (unit->triggers[j].kind == NX_TIMER_TRIGGER_CALENDAR) {
                    schedule_calendar(unit, rt, j, now, wall_now);
                }
            }
        } else {
            schedule_calendar(unit, rt, idx, now, wall_now);
        }
    }
}

/* Persistent commit decision, separated from the poll loop so the accepted /
 * rejected start paths are directly testable. Returns 1 when the on-disk
 * cursor now matches the fired occurrence, 0 when it stays pending. */
int nx_timer_commit_after_start(nx_timers *timers, nx_timer_unit *unit, nx_timer_runtime *rt,
                                nx_error start_err, uint64_t now, time_t wall_now)
{
    rt->last_trigger_wall = wall_now;
    rt->have_last_trigger = true;
    if (start_err == NX_OK && nx_timer_stamp_write(timers, unit, wall_now)) {
        rt->commit_pending = false;
        rt->persistence_degraded = false;
        return 1;
    }
    /* Keep the occurrence pending: the on-disk cursor stays behind so a
     * restart (or the retry loop) can recover it. */
    rt->commit_pending = true;
    rt->commit_wall = wall_now;
    rt->commit_retry_ms = now + NX_TIMER_COMMIT_RETRY_US;
    if (start_err == NX_OK) {
        rt->persistence_degraded = true;
        (void)snprintf(timers->last_error, sizeof(timers->last_error),
                       "cannot write persistent stamp for '%s'", unit->name);
    }
    return 0;
}

/* Commit pending persistent triggers: re-submit the start and only then write
 * the stamp. Retries are throttled to NX_TIMER_COMMIT_RETRY_US so a service
 * that keeps failing cannot spin the poll loop. */
static void retry_commit(nx_timers *timers, nx_manager *mgr, uint64_t now,
                         bool async_start)
{
    size_t i;

    for (i = 0; i < timers->unit_count; i++) {
        nx_timer_unit *unit = &timers->units[i];
        nx_timer_runtime *rt = &timers->runtimes[i];

        if (!rt->commit_pending || now < rt->commit_retry_ms) {
            continue;
        }
        {
            nx_error err = async_start
                               ? nx_manager_start_runtime_async(
                                     mgr, unit->service, NX_ACTIVATION_TIMER)
                               : nx_manager_start_from(
                                     mgr, unit->service, NX_ACTIVATION_TIMER);
            if (err == NX_OK && nx_timer_stamp_write(timers, unit, rt->commit_wall)) {
                rt->commit_pending = false;
                rt->persistence_degraded = false;
                continue;
            }
            rt->commit_retry_ms = now + NX_TIMER_COMMIT_RETRY_US;
            if (err == NX_OK) {
                rt->persistence_degraded = true;
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "cannot write persistent stamp for '%s' (retrying)",
                               unit->name);
            } else {
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "persistent timer '%s' could not start '%s': %s (retrying)",
                               unit->name, unit->service, nx_error_name(err));
            }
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
    now = now_mono_us();
    for (i = 0; i < timers->unit_count; i++) {
        const nx_timer_runtime *rt = &timers->runtimes[i];
        size_t j;
        for (j = 0; j < timers->units[i].trigger_count; j++) {
            if (rt->triggers[j].scheduled && rt->triggers[j].due < next) {
                next = rt->triggers[j].due;
            }
        }
    }
    for (i = 0; i < timers->unit_count; i++) {
        const nx_timer_runtime *rt = &timers->runtimes[i];
        if (rt->commit_pending && rt->commit_retry_ms < next) {
            next = rt->commit_retry_ms;
        }
    }
    if (next == UINT64_MAX || next <= now) {
        return 0;
    }
    delay = (next - now) / 1000ULL;
    if (delay > cap_ms) {
        return cap_ms;
    }
    return (unsigned)delay;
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
    started_at = now_mono_us();
    deadline = started_at + (uint64_t)timeout_ms * 1000ULL;
    mono_start = started_at;
    boot_now = now_boot_us();
    for (;;) {
        uint64_t now = now_mono_us();
        time_t wall_now = (time_t)(now_wall_us() / 1000000ULL);
        size_t index = 0;
        size_t trigger = 0;
        uint64_t due = 0;
        unsigned wait_ms;
        unsigned remaining_ms;
        retry_commit(timers, mgr, now, async_start);
        for (i = 0; i < timers->unit_count; i++) {
            nx_timer_unit *unit = &timers->units[i];
            nx_timer_runtime *rt = &timers->runtimes[i];
            observe_service(unit, rt, nx_manager_state(mgr, unit->service), mono_start, boot_now,
                            now);
            detect_clock_changes(unit, rt, now, wall_now);
        }
        if (earliest_due(timers, now, &index, &trigger, &due)) {
            nx_timer_unit *unit = &timers->units[index];
            nx_timer_runtime *rt = &timers->runtimes[index];
            nx_timer_trigger_kind kind = unit->triggers[trigger].kind;
            (void)snprintf(event->service, sizeof(event->service), "%s", unit->service);
            consume_trigger(timers, unit, rt, trigger, now, wall_now);
            event->due = true;
            start_err = async_start
                            ? nx_manager_start_runtime_async(
                                  mgr, unit->service, NX_ACTIVATION_TIMER)
                            : nx_manager_start_from(
                                  mgr, unit->service, NX_ACTIVATION_TIMER);
            event->error = start_err;
            rt->last_state = nx_manager_state(mgr, unit->service);
            rt->have_service_state = true;
            if (rt->last_state == NX_SERVICE_RUNNING && kind != NX_TIMER_TRIGGER_CALENDAR) {
                size_t j;
                for (j = 0; j < unit->trigger_count; j++) {
                    if (unit->triggers[j].kind == NX_TIMER_TRIGGER_UNIT_ACTIVE) {
                        schedule_relative(unit, rt, j, mono_start, boot_now, now);
                    }
                }
            }
            if (start_err != NX_OK) {
                (void)snprintf(timers->last_error, sizeof(timers->last_error),
                               "timer '%s' could not start '%s': %s", unit->name,
                               unit->service, nx_error_name(start_err));
            }
            if (kind == NX_TIMER_TRIGGER_CALENDAR && unit->persistent) {
                (void)nx_timer_commit_after_start(timers, unit, rt, start_err, now, wall_now);
            }
            return NX_OK;
        }
        if (timeout_ms == 0 || now >= deadline) {
            return NX_OK;
        }
        remaining_ms = (unsigned)((deadline - now) / 1000ULL);
        if (remaining_ms == 0) {
            remaining_ms = 1;
        }
        wait_ms = nx_timers_next_delay_ms(timers, remaining_ms);
        if (wait_ms == 0) {
            wait_ms = 1;
        }
        (void)poll(NULL, 0, (int)wait_ms);
    }
}

nx_error nx_timers_poll(nx_timers *timers, nx_manager *mgr, unsigned timeout_ms,
                        nx_timer_event *event)
{ return timers_poll_impl(timers, mgr, timeout_ms, event, false); }
nx_error nx_timers_poll_async(nx_timers *timers, nx_manager *mgr, unsigned timeout_ms, nx_timer_event *event)
{ return timers_poll_impl(timers, mgr, timeout_ms, event, true); }
