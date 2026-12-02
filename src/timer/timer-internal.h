#ifndef NEXORA_TIMER_INTERNAL_H
#define NEXORA_TIMER_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "nexora/timer/timer.h"

typedef uint64_t (*nx_timer_clock_hook)(clockid_t id);
/* Test seam: production leaves this NULL. The system Fuzz scenario advances a
 * virtual monotonic clock instead of sleeping for every timer expiry. */
void nx_timer_set_clock_hook(nx_timer_clock_hook hook);
uint64_t nx_timer_clock_us(clockid_t id);
uint64_t nx_timer_now_mono_us(void);
uint64_t nx_timer_now_boot_us(void);
uint64_t nx_timer_now_wall_us(void);
uint64_t nx_timer_ms_to_us(uint64_t ms);
uint64_t nx_timer_add_delay(uint64_t base, uint64_t delay);
uint64_t nx_timer_round_accuracy(uint64_t due, uint64_t accuracy);
bool nx_timer_state_is_inactive(nx_service_state state);
bool nx_timer_stamp_is_future_too_far(time_t stamp, time_t now);
time_t nx_timer_wall_high_water(nx_timer_runtime *rt, time_t wall_now);
uint64_t nx_timer_next_random(void);
uint64_t nx_timer_random_span(uint64_t max);
uint64_t nx_timer_random_offset(const nx_timer_unit *unit, nx_timer_runtime *rt);
uint64_t nx_timer_hash_name(const char *name);
void nx_timer_schedule_calendar(const nx_timer_unit *unit, nx_timer_runtime *rt, size_t idx,
                                uint64_t mono_now, time_t wall_now);
void nx_timer_rebase_calendar_deadlines(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                        uint64_t mono_now, time_t wall_now);
void nx_timer_recalculate_calendar_deadlines(const nx_timer_unit *unit,
                                             nx_timer_runtime *rt, uint64_t mono_now,
                                             time_t wall_now);
void nx_timer_detect_clock_changes(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                   uint64_t mono_now, time_t wall_now);
void nx_timer_detect_clock_changes_with_boot(const nx_timer_unit *unit,
                                             nx_timer_runtime *rt, uint64_t mono_now,
                                             uint64_t boot_now, time_t wall_now);
void nx_timer_drive_manager_after_accept(nx_manager *mgr);

bool nx_timer_timezone_identity(uint64_t *out);
uint64_t nx_timer_trigger_due(uint64_t base, const nx_timer_unit *unit, nx_timer_runtime *rt);
void nx_timer_schedule_relative(const nx_timer_unit *unit, nx_timer_runtime *rt, size_t idx,
                                uint64_t mono_start, uint64_t boot_now, uint64_t mono_now,
                                uint64_t state_since_us);
void nx_timer_apply_transitions(const nx_timer_unit *unit, nx_timer_runtime *rt,
                                const nx_service_transition *transitions, size_t count,
                                uint64_t mono_start, uint64_t boot_now, uint64_t mono_now);
void nx_timer_observe_service(const nx_manager *mgr, const nx_timer_unit *unit,
                               nx_timer_runtime *rt, uint64_t mono_start,
                               uint64_t boot_now, uint64_t mono_now);
bool nx_timer_timezone_identity_at(const char *localtime_path, const char *timezone_path,
                                   uint64_t *out);
long nx_timer_local_tz_offset(time_t now);
typedef bool (*nx_timer_identity_hook)(uint64_t *out);
void nx_timer_set_identity_hook(nx_timer_identity_hook hook);
void nx_timer_set_tz_offset_hook(long (*hook)(time_t now));

#define NX_TIMER_STAMP_MAX 640
#define NX_STAMP_OK 0
#define NX_STAMP_MISSING 1
#define NX_STAMP_INVALID (-1)
#define NX_TIMER_STAMP_FUTURE_SEC 86400ULL

/* Stamp file helpers implemented in timer-stamp.c. The state directory is
 * validated for symlink/owner/mode trust before any stamp operation. */
int nx_timer_state_dir_check(const char *dir);
int nx_timer_stamp_read(const nx_timers *timers, const nx_timer_unit *unit, time_t *stamp);
bool nx_timer_stamp_write(const nx_timers *timers, const nx_timer_unit *unit, time_t stamp);

/* Persistent-calendar commit after a start attempt. Returns 1 when the stamp
 * file was advanced, 0 when the occurrence remains pending. */
int nx_timer_commit_after_start(nx_timers *timers, nx_timer_unit *unit,
                                nx_timer_runtime *rt, nx_error start_err,
                                uint64_t now, time_t wall_now);

#endif
