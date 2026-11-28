#define _POSIX_C_SOURCE 200809L

#include "calendar-internal.h"

#include <strings.h>

#define CAL_YEAR_MIN 1970
#define CAL_YEAR_MAX 2200

bool nx_calendar_set_shorthand(const char *s, nx_calendar *cal)
{
    int single;

    cal->any_year = true;
    cal->any_month = true;
    cal->any_day = true;
    cal->any_hour = true;
    cal->any_minute = true;
    cal->any_weekday = true;
    cal->year_start = CAL_YEAR_MIN;
    cal->year_end = CAL_YEAR_MAX;
    cal->year_step = 1;
    cal->months = 0x1ffe;
    cal->days = 0xfffffffeu;
    cal->hours = 0xffffffu;
    cal->minutes = UINT64_MAX & ((1ULL << 60) - 1);
    cal->seconds = UINT64_MAX & ((1ULL << 60) - 1);
    cal->weekdays = 0x7f;
    if (strcasecmp(s, "minutely") == 0) {
        cal->seconds = 1;
        cal->any_second = false;
        cal->kind = NX_CALENDAR_MINUTELY;
    } else if (strcasecmp(s, "hourly") == 0) {
        cal->minutes = 1;
        cal->seconds = 1;
        cal->any_minute = false;
        cal->any_second = false;
        cal->kind = NX_CALENDAR_HOURLY;
    } else if (strcasecmp(s, "daily") == 0) {
        cal->hours = 1;
        cal->minutes = 1;
        cal->seconds = 1;
        cal->any_hour = false;
        cal->any_minute = false;
        cal->any_second = false;
        cal->kind = NX_CALENDAR_DAILY;
    } else if (strcasecmp(s, "weekly") == 0) {
        cal->hours = 1;
        cal->minutes = 1;
        cal->seconds = 1;
        cal->any_hour = false;
        cal->any_minute = false;
        cal->any_second = false;
        cal->any_weekday = false;
        cal->weekdays = 1u << 1;
        cal->kind = NX_CALENDAR_WEEKLY;
    } else if (strcasecmp(s, "monthly") == 0) {
        cal->hours = 1;
        cal->minutes = 1;
        cal->seconds = 1;
        cal->days = 2;
        cal->any_day = false;
        cal->any_hour = false;
        cal->any_minute = false;
        cal->any_second = false;
        cal->kind = NX_CALENDAR_MONTHLY;
    } else if (strcasecmp(s, "quarterly") == 0) {
        cal->hours = 1;
        cal->minutes = 1;
        cal->seconds = 1;
        cal->days = 2;
        cal->months = (1u << 1) | (1u << 4) | (1u << 7) | (1u << 10);
        cal->any_month = false;
        cal->any_day = false;
        cal->any_hour = false;
        cal->any_minute = false;
        cal->any_second = false;
        cal->kind = NX_CALENDAR_QUARTERLY;
    } else if (strcasecmp(s, "semiannually") == 0) {
        cal->hours = 1;
        cal->minutes = 1;
        cal->seconds = 1;
        cal->days = 2;
        cal->months = (1u << 1) | (1u << 7);
        cal->any_month = false;
        cal->any_day = false;
        cal->any_hour = false;
        cal->any_minute = false;
        cal->any_second = false;
        cal->kind = NX_CALENDAR_SEMIANNUALLY;
    } else if (strcasecmp(s, "yearly") == 0 || strcasecmp(s, "annually") == 0) {
        cal->hours = 1;
        cal->minutes = 1;
        cal->seconds = 1;
        cal->days = 2;
        cal->months = (1u << 1);
        cal->any_month = false;
        cal->any_day = false;
        cal->any_hour = false;
        cal->any_minute = false;
        cal->any_second = false;
        cal->kind = NX_CALENDAR_YEARLY;
    } else {
        return false;
    }
    (void)single;
    return true;
}
