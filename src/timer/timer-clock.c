#define _GNU_SOURCE
#include "nexora/timer/timer.h"
#include "timer-internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef CLOCK_BOOTTIME
#define CLOCK_BOOTTIME CLOCK_MONOTONIC
#endif

#define NX_CLOCK_JUMP_SEC 2

static int64_t sat_sub_i64(int64_t a, int64_t b);

static uint64_t seconds_to_us_sat(int64_t seconds)
{
    if (seconds <= 0) {
        return 0;
    }
    if ((uint64_t)seconds > UINT64_MAX / 1000000ULL) {
        return UINT64_MAX;
    }
    return (uint64_t)seconds * 1000000ULL;
}

static nx_timer_clock_hook g_clock_hook;

void nx_timer_set_clock_hook(nx_timer_clock_hook hook)
{
    g_clock_hook = hook;
}

uint64_t nx_timer_clock_us(clockid_t id)
{
    struct timespec ts;

    if (g_clock_hook != NULL) {
        return g_clock_hook(id);
    }
    if (clock_gettime(id, &ts) != 0 || ts.tv_sec < 0) {
        return 0;
    }
    {
        uint64_t sec = (uint64_t)ts.tv_sec;
        uint64_t usec = (uint64_t)ts.tv_nsec / 1000ULL;

        if (sec > (UINT64_MAX - usec) / 1000000ULL) {
            return UINT64_MAX;
        }
        return sec * 1000000ULL + usec;
    }
}
uint64_t nx_timer_now_mono_us(void)
{
    return nx_timer_clock_us(CLOCK_MONOTONIC);
}
uint64_t nx_timer_now_boot_us(void)
{
    return nx_timer_clock_us(CLOCK_BOOTTIME);
}
uint64_t nx_timer_now_wall_us(void)
{
    time_t now = time(NULL);

    return now < 0 ? 0 : seconds_to_us_sat((int64_t)now);
}
uint64_t nx_timer_ms_to_us(uint64_t ms)
{
    if (ms > UINT64_MAX / 1000ULL) {
        return UINT64_MAX;
    }
    return ms * 1000ULL;
}

uint64_t nx_timer_add_delay(uint64_t base, uint64_t delay)
{
    if (delay > UINT64_MAX - base) {
        return UINT64_MAX;
    }
    return base + delay;
}

uint64_t nx_timer_round_accuracy(uint64_t due, uint64_t accuracy)
{
    uint64_t rounded;

    if (accuracy == 0 || due == 0) {
        return due;
    }
    if (due > UINT64_MAX - (accuracy - 1ULL)) {
        return due;
    }
    rounded = (due + accuracy - 1ULL) / accuracy;
    if (rounded > UINT64_MAX / accuracy) {
        return due;
    }
    return rounded * accuracy;
}

bool nx_timer_state_is_inactive(nx_service_state state)
{
    return state == NX_SERVICE_STOPPED || state == NX_SERVICE_FAILED;
}

bool nx_timer_stamp_is_future_too_far(time_t stamp, time_t now)
{
    if (stamp <= now) {
        return false;
    }
    return (long double)stamp - (long double)now >
           (long double)NX_TIMER_STAMP_FUTURE_SEC;
}

/* Wall-clock watermarks never move backwards. A backwards clock jump must not
 * make an already-persisted occurrence look uncommitted. */
time_t nx_timer_wall_high_water(nx_timer_runtime *rt, time_t wall_now)
{
    if (!rt->have_last_trigger || wall_now > rt->last_trigger_wall) {
        rt->last_trigger_wall = wall_now;
        rt->have_last_trigger = true;
    }
    return rt->last_trigger_wall;
}

uint64_t nx_timer_hash_name(const char *name)
{
    uint64_t h = 1469598103934665603ULL;

    while (*name != '\0') {
        h ^= (uint64_t)(unsigned char)*name++;
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t nx_timer_next_random(void)
{
    static uint64_t state = 0;

    if (state == 0) {
        state = nx_timer_clock_us(CLOCK_MONOTONIC) ^ ((uint64_t)getpid() << 32) ^ 0x9e3779b97f4a7c15ULL;
        if (state == 0) {
            state = 1;
        }
    }
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

uint64_t nx_timer_random_span(uint64_t max) { return max == UINT64_MAX ? UINT64_MAX : max + 1; }

uint64_t nx_timer_random_offset(const nx_timer_unit *unit, nx_timer_runtime *rt)
{
    if (unit->randomized_delay_us == 0) return 0;
    if (unit->fixed_random_delay) return rt->random_offset_us;
    return nx_timer_next_random() % nx_timer_random_span(unit->randomized_delay_us);
}

uint64_t nx_timer_trigger_due(uint64_t base, const nx_timer_unit *unit, nx_timer_runtime *rt)
{
    return nx_timer_round_accuracy(nx_timer_add_delay(base, nx_timer_random_offset(unit, rt)), unit->accuracy_us);
}

void nx_timer_schedule_calendar(const nx_timer_unit *unit, nx_timer_runtime *rt, size_t idx,
                              uint64_t mono_now, time_t wall_now)
{
    nx_timer_trigger_runtime *slot = &rt->triggers[idx];
    const nx_calendar *cal = &unit->triggers[idx].calendar;
    time_t ref = wall_now;
    time_t next;

    /* A persistent stamp slightly ahead of the wall clock (skew or a clock
     * rollback) is still authoritative for this timer. Scheduling from
     * wall_now alone could enqueue an occurrence that is earlier than the
     * already-persisted trigger and fire the same slot twice. */
    if (unit->persistent && rt->have_last_trigger && rt->last_trigger_wall > ref) {
        ref = rt->last_trigger_wall;
    }
    next = nx_calendar_next(cal, ref);

    slot->scheduled = false;
    slot->calendar = true;
    if (unit->persistent && rt->have_last_trigger) {
        time_t missed = nx_calendar_next(cal, rt->last_trigger_wall);
        if (missed != (time_t)-1 && missed <= wall_now) {
            slot->scheduled = true;
            slot->calendar_wall = missed;
            slot->due = nx_timer_trigger_due(mono_now, unit, rt);
            return;
        }
    }
    if (next == (time_t)-1 || (int64_t)next < 0) {
        rt->elapsed = true;
        return;
    }
    slot->calendar_wall = next;
    slot->scheduled = true;
    {
        int64_t delay_s = sat_sub_i64((int64_t)next, (int64_t)wall_now);
        uint64_t delay_us = delay_s <= 0 ? 0 : seconds_to_us_sat(delay_s);
        slot->due = nx_timer_trigger_due(nx_timer_add_delay(mono_now, delay_us), unit, rt);
    }
}

static int64_t sat_sub_i64(int64_t a, int64_t b)
{
    if (b > 0 && a < INT64_MIN + b) {
        return INT64_MIN;
    }
    if (b < 0 && a > INT64_MAX + b) {
        return INT64_MAX;
    }
    return a - b;
}

static uint64_t abs_diff_i64(int64_t a, int64_t b)
{
    int64_t d = sat_sub_i64(a, b);

    if (d >= 0) {
        return (uint64_t)d;
    }
    return (uint64_t)(-(d + 1)) + 1ULL;
}

static int64_t seconds_to_us_i64(int64_t seconds)
{
    if (seconds > INT64_MAX / 1000000LL) {
        return INT64_MAX;
    }
    if (seconds < INT64_MIN / 1000000LL) {
        return INT64_MIN;
    }
    return seconds * 1000000LL;
}

static uint64_t shift_due_us(uint64_t due, int64_t delta)
{
    if (delta < 0) {
        uint64_t back = (uint64_t)(-(delta + 1)) + 1ULL;
        return due > back ? due - back : 0;
    }
    if (due > UINT64_MAX - (uint64_t)delta) {
        return UINT64_MAX;
    }
    return due + (uint64_t)delta;
}

void nx_timer_rebase_calendar_deadlines(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                        uint64_t mono_now, time_t wall_now)
{
    uint64_t mono_delta = mono_now >= rt->last_mono
                              ? mono_now - rt->last_mono : 0;
    int64_t mono_delta_us = mono_delta > (uint64_t)INT64_MAX
                                ? INT64_MAX : (int64_t)mono_delta;
    int64_t wall_delta_s = sat_sub_i64((int64_t)wall_now, (int64_t)rt->last_wall);
    int64_t wall_delta_us = seconds_to_us_i64(wall_delta_s);
    int64_t shift_us = sat_sub_i64(mono_delta_us, wall_delta_us);
    size_t i;

    for (i = 0; i < unit->trigger_count; i++) {
        nx_timer_trigger_runtime *slot = &rt->triggers[i];
        if (unit->triggers[i].kind != NX_TIMER_TRIGGER_CALENDAR ||
            !slot->scheduled || !slot->calendar) {
            continue;
        }
        /* Preserve the absolute wall-clock deadline while the monotonic
         * clock keeps running. A forward jump that passes the deadline
         * leaves due <= now so the next poll fires the missed occurrence;
         * a backward jump extends it instead of firing early. */
        slot->due = shift_due_us(slot->due, shift_us);
        if (slot->due <= mono_now) {
            slot->due = mono_now;
        }
    }
}

void nx_timer_recalculate_calendar_deadlines(const nx_timer_unit *unit,
                                             nx_timer_runtime *rt, uint64_t mono_now,
                                             time_t wall_now)
{
    size_t i;

    for (i = 0; i < unit->trigger_count; i++) {
        if (unit->triggers[i].kind == NX_TIMER_TRIGGER_CALENDAR) {
            /* A timezone change alters the local wall interpretation of the
             * same absolute instant, so rebasing calendar_wall is wrong.
             * Recompute the next occurrence under the new timezone. */
            nx_timer_schedule_calendar(unit, rt, i, mono_now, wall_now);
        }
    }
}

void nx_timer_detect_clock_changes_with_boot(const nx_timer_unit *unit,
                                             nx_timer_runtime *rt, uint64_t mono_now,
                                             uint64_t boot_now, time_t wall_now)
{
    uint64_t tz_id = 0;
    bool tz_ok = nx_timer_timezone_identity(&tz_id);
    bool tz_identity_changed = tz_ok && rt->last_tz_identity_valid &&
                               tz_id != rt->last_tz_identity;
    long off;
    size_t i;

    if (tz_identity_changed) {
        tzset();
    }
    off = nx_timer_local_tz_offset(wall_now);

    if (!rt->have_clock_baseline) {
        rt->have_clock_baseline = true;
        rt->last_wall = wall_now;
        rt->last_mono = mono_now;
        rt->last_boot = boot_now;
        rt->last_tz_offset = off;
        rt->last_tz_identity = tz_ok ? tz_id : 0;
        rt->last_tz_identity_valid = tz_ok;
        return;
    }
    {
        int64_t wall_delta = sat_sub_i64((int64_t)wall_now,
                                         (int64_t)rt->last_wall);
        uint64_t mono_us = mono_now >= rt->last_mono
                               ? (mono_now - rt->last_mono) / 1000000ULL : 0;
        int64_t mono_delta = mono_us > (uint64_t)INT64_MAX
                                 ? INT64_MAX : (int64_t)mono_us;
        uint64_t prev_boot = rt->last_boot != 0 ? rt->last_boot : rt->last_mono;
        uint64_t boot_us = boot_now >= prev_boot
                               ? (boot_now - prev_boot) / 1000000ULL : 0;
        int64_t boot_delta = boot_us > (uint64_t)INT64_MAX
                                 ? INT64_MAX : (int64_t)boot_us;

        if (abs_diff_i64(wall_delta, mono_delta) > NX_CLOCK_JUMP_SEC) {
            nx_timer_rebase_calendar_deadlines(unit, rt, mono_now, wall_now);
        }
        if (abs_diff_i64(wall_delta, boot_delta) > NX_CLOCK_JUMP_SEC) {
            for (i = 0; i < unit->trigger_count; i++) {
                if (unit->triggers[i].kind == NX_TIMER_TRIGGER_CLOCK_CHANGE) {
                    rt->triggers[i].scheduled = true;
                    rt->triggers[i].due = mono_now;
                    rt->triggers[i].calendar = false;
                }
            }
        }
    }
    if (tz_ok && (off != rt->last_tz_offset || tz_identity_changed)) {
        nx_timer_recalculate_calendar_deadlines(unit, rt, mono_now, wall_now);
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
    rt->last_boot = boot_now;
    if (tz_ok) {
        rt->last_tz_offset = off;
        rt->last_tz_identity = tz_id;
        rt->last_tz_identity_valid = true;
    }
}

void nx_timer_detect_clock_changes(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                   uint64_t mono_now, time_t wall_now)
{
    nx_timer_detect_clock_changes_with_boot(unit, rt, mono_now, mono_now, wall_now);
}
