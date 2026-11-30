#define _POSIX_C_SOURCE 200809L

#include "nexora/timer/timer.h"
#include "calendar-internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CAL_YEAR_MIN 1970
#define CAL_YEAR_MAX 2200

static bool leap_year(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

static int days_in_month(int y, int m)
{
    static const int dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) {
        return 0;
    }
    if (m == 2 && leap_year(y)) {
        return 29;
    }
    return dim[m - 1];
}

static int weekday_of(int y, int m, int d)
{
    int64_t era;
    unsigned yoe;
    unsigned doy;
    unsigned doe;
    int64_t days;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    days = era * 146097 + (int64_t)doe - 719468;
    return (int)((days >= 0 ? days : days + 7) % 7 + 4) % 7;
}

static bool civil_from_days(int64_t z, int *y, int *m, int *d)
{
    int64_t era;
    unsigned doe;
    unsigned yoe;
    unsigned doy;
    unsigned mp;
    unsigned month;

    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    month = mp + (mp < 10 ? 3 : -9);
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)month;
    {
        int64_t year = (int64_t)yoe + era * 400 + (month <= 2);
        if (year < CAL_YEAR_MIN || year > CAL_YEAR_MAX) {
            return false;
        }
        *y = (int)year;
    }
    return true;
}

static bool year_matches(const nx_calendar *cal, int y)
{
    int idx;

    if (cal->any_year) {
        return true;
    }
    idx = y - CAL_YEAR_MIN;
    return idx >= 0 && idx <= CAL_YEAR_MAX - CAL_YEAR_MIN &&
           (cal->years[idx / 64] & (1ULL << (idx % 64))) != 0;
}

static bool date_matches(const nx_calendar *cal, int y, int m, int d, int wday)
{
    int dim;
    bool day_ok;

    if (!year_matches(cal, y) || (cal->months & (1u << m)) == 0) {
        return false;
    }
    dim = days_in_month(y, m);
    day_ok = cal->any_day || (d >= 1 && d <= 31 && (cal->days & (1u << d)) != 0);
    if (cal->last_day && d == dim) {
        day_ok = true;
    }
    if (!day_ok) {
        return false;
    }
    return cal->any_weekday || (cal->weekdays & (uint8_t)(1u << wday)) != 0;
}

static time_t local_next(const nx_calendar *cal, time_t after)
{
    struct tm start;
    int y;
    int m;
    int d;

    int64_t start_year64;
    int start_year;

    if (localtime_r(&after, &start) == NULL) {
        return (time_t)-1;
    }
    start_year64 = (int64_t)start.tm_year + 1900;
    if (start_year64 > CAL_YEAR_MAX) {
        return (time_t)-1;
    }
    if (start_year64 < CAL_YEAR_MIN) {
        /* Calendar support starts at 1970. Clamp instead of walking
         * day-by-day through a possibly enormous pre-1970 range. */
        y = CAL_YEAR_MIN;
        m = 1;
        d = 1;
        start_year = -1;
    } else {
        y = (int)start_year64;
        m = start.tm_mon + 1;
        d = start.tm_mday;
        start_year = y;
    }
    while (y <= (cal->any_year ? CAL_YEAR_MAX : cal->year_end)) {
        if (date_matches(cal, y, m, d, weekday_of(y, m, d))) {
            bool anchor_day = y == start_year && m == start.tm_mon + 1 &&
                              d == start.tm_mday;
            int h0 = anchor_day ? start.tm_hour : 0;
            int mi0 = (anchor_day && h0 == start.tm_hour) ? start.tm_min : 0;
            int s0 = (anchor_day && h0 == start.tm_hour && mi0 == start.tm_min)
                         ? start.tm_sec
                         : 0;
            int h;
            int mi;
            int s;
            for (h = h0; h < 24; h++) {
                if ((cal->hours & (1u << h)) == 0) {
                    continue;
                }
                for (mi = (h == h0 ? mi0 : 0); mi < 60; mi++) {
                    if ((cal->minutes & (1ULL << mi)) == 0) {
                        continue;
                    }
                    for (s = (h == h0 && mi == mi0 ? s0 : 0); s < 60; s++) {
                        struct tm tm;
                        struct tm check;
                        time_t candidate;
                        if ((cal->seconds & (1ULL << s)) == 0) {
                            continue;
                        }
                        memset(&tm, 0, sizeof(tm));
                        tm.tm_year = y - 1900;
                        tm.tm_mon = m - 1;
                        tm.tm_mday = d;
                        tm.tm_hour = h;
                        tm.tm_min = mi;
                        tm.tm_sec = s;
                        tm.tm_isdst = -1;
                        errno = 0;
                        candidate = mktime(&tm);
                        if (candidate == (time_t)-1) {
                            if (errno == EOVERFLOW) {
                                /* The platform time_t cannot represent this
                                 * local occurrence. Do not keep scanning to
                                 * 2200 and do not wrap a negative value into
                                 * an immediate Timer fire. */
                                return (time_t)-1;
                            }
                            continue;
                        }
                        if (candidate <= after) {
                            continue;
                        }
                        localtime_r(&candidate, &check);
                        if (check.tm_year == tm.tm_year && check.tm_mon == tm.tm_mon &&
                            check.tm_mday == tm.tm_mday && check.tm_hour == tm.tm_hour &&
                            check.tm_min == tm.tm_min && check.tm_sec == tm.tm_sec) {
                            return candidate;
                        }
                    }
                }
            }
        }
        if (++d > days_in_month(y, m)) {
            d = 1;
            if (++m > 12) {
                m = 1;
                y++;
            }
        }
    }
    return (time_t)-1;
}

static time_t utc_next(const nx_calendar *cal, time_t after)
{
    int64_t day_index = after / 86400;
    int64_t start_day = day_index;
    int secs = (int)(after % 86400);
    int y;
    int m;
    int d;
    int hour;
    int minute;
    int second;

    if (secs < 0) {
        day_index--;
        secs += 86400;
    }
    if (day_index < 0) {
        /* Calendar support starts at the epoch. Avoid scanning backwards
         * through an arbitrarily large pre-1970 day range. */
        day_index = 0;
        start_day = 0;
        secs = 0;
    }
    if (!civil_from_days(day_index, &y, &m, &d)) {
        return (time_t)-1;
    }
    hour = secs / 3600;
    minute = (secs % 3600) / 60;
    second = secs % 60;
    while (y <= (cal->any_year ? CAL_YEAR_MAX : cal->year_end)) {
        if (date_matches(cal, y, m, d, weekday_of(y, m, d))) {
            bool anchor_day = day_index == start_day;
            int h0 = anchor_day ? hour : 0;
            int mi0 = (anchor_day && h0 == hour) ? minute : 0;
            int s0 = (anchor_day && h0 == hour && mi0 == minute) ? second : 0;
            int h;
            int mi;
            int s;
            for (h = h0; h < 24; h++) {
                if ((cal->hours & (1u << h)) == 0) {
                    continue;
                }
                for (mi = (h == h0 ? mi0 : 0); mi < 60; mi++) {
                    if ((cal->minutes & (1ULL << mi)) == 0) {
                        continue;
                    }
                    for (s = (h == h0 && mi == mi0 ? s0 : 0); s < 60; s++) {
                        int64_t candidate;
                        if ((cal->seconds & (1ULL << s)) == 0) {
                            continue;
                        }
                        candidate = (int64_t)day_index * 86400 + (int64_t)h * 3600 +
                                    (int64_t)mi * 60 + s;
                        if (candidate > after) {
                            time_t result = (time_t)candidate;
                            /* On 32-bit time_t, a valid year up to 2200 can
                             * overflow and wrap negative. Returning that
                             * value would make the Timer schedule an
                             * occurrence immediately. Treat it as outside the
                             * platform's representable calendar horizon. */
                            if (candidate >= 0 && (int64_t)result == candidate) {
                                return result;
                            }
                        }
                    }
                }
            }
        }
        day_index++;
        if (++d > days_in_month(y, m)) {
            d = 1;
            if (++m > 12) {
                m = 1;
                y++;
            }
        }
    }
    return (time_t)-1;
}

/* A corrupted public nx_calendar can carry non-empty but mutually
 * impossible masks (for example February with day 31). Without this check
 * local_next()/utc_next() would scan every second until year 2200. Fail fast
 * instead of turning a bad calendar into a CPU denial of service. */
bool nx_calendar_selection_possible(const nx_calendar *cal)
{
    int y;

    /* Every bit mask must contain at least one value the loops can actually
     * visit. Non-zero junk above the valid range would otherwise pass the
     * caller's simple != 0 checks and scan a huge empty space. */
    if ((cal->months & 0x1FFEu) == 0) {
        return false;
    }
    if (!cal->any_day && !cal->last_day && (cal->days & 0xFFFFFFFEu) == 0) {
        return false;
    }
    if ((cal->hours & 0x00FFFFFFu) == 0) {
        return false;
    }
    if ((cal->minutes & ((1ULL << 60) - 1)) == 0) {
        return false;
    }
    if ((cal->seconds & ((1ULL << 60) - 1)) == 0) {
        return false;
    }
    if (!cal->any_weekday && (cal->weekdays & 0x7Fu) == 0) {
        return false;
    }

    if (cal->any_year) {
        int month;
        for (month = 1; month <= 12; month++) {
            int max_day;
            int day;

            if ((cal->months & (1u << month)) == 0) {
                continue;
            }
            if (cal->any_day || cal->last_day) {
                return true;
            }
            max_day = days_in_month(2000, month);
            for (day = 1; day <= 31; day++) {
                if ((cal->days & (1u << day)) != 0 && day <= max_day) {
                    return true;
                }
            }
        }
        return false;
    }
    for (y = CAL_YEAR_MIN; y <= cal->year_end && y <= CAL_YEAR_MAX; y++) {
        int idx = y - CAL_YEAR_MIN;
        int month;

        if ((cal->years[idx / 64] & (1ULL << (idx % 64))) == 0) {
            continue;
        }
        for (month = 1; month <= 12; month++) {
            int max_day;
            int day;

            if ((cal->months & (1u << month)) == 0) {
                continue;
            }
            if (cal->any_day || cal->last_day) {
                return true;
            }
            max_day = days_in_month(y, month);
            for (day = 1; day <= 31; day++) {
                if ((cal->days & (1u << day)) != 0 && day <= max_day) {
                    return true;
                }
            }
        }
    }
    return false;
}

time_t nx_calendar_next(const nx_calendar *calendar, time_t after)
{
    size_t i;
    bool have_year = false;

    if (calendar == NULL || calendar->months == 0 ||
        (!calendar->any_day && !calendar->last_day && calendar->days == 0) ||
        calendar->hours == 0 || calendar->minutes == 0 || calendar->seconds == 0 ||
        (!calendar->any_weekday && calendar->weekdays == 0)) {
        return (time_t)-1;
    }
    if (!calendar->any_year && (calendar->year_end < CAL_YEAR_MIN ||
                                calendar->year_end > CAL_YEAR_MAX)) {
        return (time_t)-1;
    }
    if (!calendar->any_year) {
        for (i = 0; i < 4; i++) {
            if (calendar->years[i] != 0) {
                have_year = true;
                break;
            }
        }
        if (!have_year || calendar->year_end < CAL_YEAR_MIN) {
            return (time_t)-1;
        }
    }
    if (!nx_calendar_selection_possible(calendar)) {
        return (time_t)-1;
    }
    return calendar->utc ? utc_next(calendar, after) : local_next(calendar, after);
}

const char *nx_calendar_kind_name(nx_calendar_kind kind)
{
    switch (kind) {
    case NX_CALENDAR_MINUTELY: return "minutely";
    case NX_CALENDAR_HOURLY: return "hourly";
    case NX_CALENDAR_DAILY: return "daily";
    case NX_CALENDAR_WEEKLY: return "weekly";
    case NX_CALENDAR_MONTHLY: return "monthly";
    case NX_CALENDAR_QUARTERLY: return "quarterly";
    case NX_CALENDAR_SEMIANNUALLY: return "semiannually";
    case NX_CALENDAR_YEARLY: return "yearly";
    case NX_CALENDAR_TIME_OF_DAY: return "time-of-day";
    case NX_CALENDAR_DATE_TIME: return "date-time";
    case NX_CALENDAR_CUSTOM: return "calendar";
    default: return "none";
    }
}
