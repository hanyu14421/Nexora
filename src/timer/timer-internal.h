#ifndef NEXORA_TIMER_INTERNAL_H
#define NEXORA_TIMER_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "nexora/timer/timer.h"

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
