#ifndef NEXORA_TIMER_INTERNAL_H
#define NEXORA_TIMER_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

bool nx_timer_timezone_identity(uint64_t *out);
bool nx_timer_timezone_identity_at(const char *localtime_path, const char *timezone_path,
                                   uint64_t *out);
long nx_timer_local_tz_offset(time_t now);
typedef bool (*nx_timer_identity_hook)(uint64_t *out);
void nx_timer_set_identity_hook(nx_timer_identity_hook hook);
void nx_timer_set_tz_offset_hook(long (*hook)(time_t now));

#endif
