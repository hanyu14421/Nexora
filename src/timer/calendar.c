#define _POSIX_C_SOURCE 200809L

#include "nexora/timer/timer.h"

#include "calendar-internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define CAL_YEAR_MIN 1970
#define CAL_YEAR_MAX 2200

static void diag_set(nx_unit_diag *diag, const char *message)
{
    if (diag == NULL) {
        return;
    }
    diag->line = 0;
    (void)snprintf(diag->message, sizeof(diag->message), "%.255s", message);
}

static bool one_bit(uint64_t bits, int min, int *out)
{
    int i;
    int found = -1;

    for (i = min; i < 64; i++) {
        if ((bits & (1ULL << i)) != 0) {
            if (found >= 0) {
                return false;
            }
            found = i;
        }
    }
    if (found < 0) {
        return false;
    }
    if (out != NULL) {
        *out = found;
    }
    return true;
}

static int parse_uint(const char *s, int *out)
{
    char *end = NULL;
    long v;

    if (s == NULL || s[0] == '\0') {
        return 0;
    }
    v = strtol(s, &end, 10);
    if (end == NULL || *end != '\0' || v < 0 || v > CAL_YEAR_MAX) {
        return 0;
    }
    *out = (int)v;
    return 1;
}

/* strtok_r() silently skips empty list elements, so "1,,2" and "1," would be
 * accepted as valid. Calendar fields are a security-sensitive config surface;
 * reject those malformed lists instead of guessing the author's intent. */
static bool list_has_empty_component(const char *text)
{
    size_t i;
    size_t n = strlen(text);

    if (n == 0 || text[0] == ',' || text[n - 1] == ',') {
        return true;
    }
    for (i = 0; i + 1 < n; i++) {
        if (text[i] == ',' && text[i + 1] == ',') {
            return true;
        }
    }
    return false;
}

static bool parse_field(const char *text, int min, int max, uint64_t *bits, bool *any,
                        nx_unit_diag *diag, const char *name)
{
    char buf[NX_TIMER_CAL_MAX];
    char *save = NULL;
    char *tok;
    int count = 0;

    if (text == NULL || text[0] == '\0' || strlen(text) >= sizeof(buf) ||
        list_has_empty_component(text)) {
        diag_set(diag, "empty or oversized calendar field");
        return false;
    }
    (void)snprintf(buf, sizeof(buf), "%s", text);
    *bits = 0;
    if (any != NULL) {
        *any = false;
    }
    for (tok = strtok_r(buf, ",", &save); tok != NULL; tok = strtok_r(NULL, ",", &save)) {
        char *slash = strchr(tok, '/');
        char *dots;
        int step = 1;
        int lo;
        int hi;
        int i;

        count++;
        if (slash != NULL) {
            *slash = '\0';
            if (!parse_uint(slash + 1, &step) || step <= 0) {
                diag_set(diag, "invalid calendar step");
                return false;
            }
        }
        dots = strstr(tok, "..");
        if (strcmp(tok, "*") == 0) {
            lo = min;
            hi = max;
            if (any != NULL && slash == NULL) {
                *any = true;
            }
        } else if (dots != NULL) {
            *dots = '\0';
            if (!parse_uint(tok, &lo) || !parse_uint(dots + 2, &hi) || lo > hi) {
                diag_set(diag, "invalid calendar range");
                return false;
            }
        } else if (slash != NULL) {
            if (!parse_uint(tok, &lo)) {
                diag_set(diag, "invalid calendar value");
                return false;
            }
            hi = max;
        } else {
            if (!parse_uint(tok, &lo)) {
                diag_set(diag, "invalid calendar value");
                return false;
            }
            hi = lo;
        }
        /* A stepped value such as 72/2 in a seconds field has lo > max.
         * Without this check the loop below adds no bits but parsing succeeds,
         * leaving the calendar matcher with an impossible field. */
        if (lo < min || lo > max || hi > max || lo < 0 || hi < 0) {
            char msg[128];
            (void)snprintf(msg, sizeof(msg), "%s out of range", name);
            diag_set(diag, msg);
            return false;
        }
        for (i = lo; i <= hi; i += step) {
            *bits |= 1ULL << i;
        }
    }
    if (count == 0 || *bits == 0) {
        diag_set(diag, "empty calendar field");
        return false;
    }
    return true;
}

static int weekday_name(const char *s)
{
    static const char *names[7] = {"sunday", "monday", "tuesday", "wednesday",
                                   "thursday", "friday", "saturday"};
    size_t i;
    size_t n = strlen(s);

    /* Match a 3+ character prefix of the full weekday name. The old test
     * compared only the first three characters, so nonsense such as "monkey"
     * silently became Monday. */
    for (i = 0; i < 7; i++) {
        if (n >= 3 && n <= strlen(names[i]) && strncasecmp(s, names[i], n) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool parse_weekdays(const char *text, nx_calendar *cal, nx_unit_diag *diag)
{
    char buf[NX_TIMER_CAL_MAX];
    char *save = NULL;
    char *tok;
    int count = 0;

    if (strlen(text) >= sizeof(buf) || list_has_empty_component(text)) {
        diag_set(diag, "oversized or malformed weekday list");
        return false;
    }
    (void)snprintf(buf, sizeof(buf), "%s", text);
    cal->weekdays = 0;
    cal->any_weekday = false;
    for (tok = strtok_r(buf, ",", &save); tok != NULL; tok = strtok_r(NULL, ",", &save)) {
        char *dots = strstr(tok, "..");
        int lo;
        int hi;
        int i;

        count++;
        if (strcmp(tok, "*") == 0) {
            cal->any_weekday = true;
            cal->weekdays = 0x7f;
            continue;
        }
        if (dots != NULL) {
            *dots = '\0';
            lo = weekday_name(tok);
            hi = weekday_name(dots + 2);
            if (lo < 0 || hi < 0) {
                diag_set(diag, "invalid weekday range");
                return false;
            }
            for (i = lo;; i = (i + 1) % 7) {
                cal->weekdays |= (uint8_t)(1u << i);
                if (i == hi) {
                    break;
                }
            }
        } else {
            lo = weekday_name(tok);
            if (lo < 0) {
                diag_set(diag, "invalid weekday");
                return false;
            }
            cal->weekdays |= (uint8_t)(1u << lo);
        }
    }
    return count > 0;
}

static bool year_bit(const uint64_t bits[4], int y)
{
    int idx = y - CAL_YEAR_MIN;
    return idx >= 0 && idx <= CAL_YEAR_MAX - CAL_YEAR_MIN &&
           (bits[idx / 64] & (1ULL << (idx % 64))) != 0;
}

static void year_set(uint64_t bits[4], int y)
{
    int idx = y - CAL_YEAR_MIN;
    if (idx >= 0 && idx <= CAL_YEAR_MAX - CAL_YEAR_MIN) {
        bits[idx / 64] |= 1ULL << (idx % 64);
    }
}

static bool parse_year_field(const char *text, uint64_t bits[4], bool *any, nx_unit_diag *diag)
{
    char buf[NX_TIMER_CAL_MAX];
    char *save = NULL;
    char *tok;
    int count = 0;

    if (text == NULL || text[0] == '\0' || strlen(text) >= sizeof(buf) ||
        list_has_empty_component(text)) {
        diag_set(diag, "empty, oversized or malformed calendar year");
        return false;
    }
    (void)snprintf(buf, sizeof(buf), "%s", text);
    memset(bits, 0, 4 * sizeof(uint64_t));
    *any = false;
    for (tok = strtok_r(buf, ",", &save); tok != NULL; tok = strtok_r(NULL, ",", &save)) {
        char *slash = strchr(tok, '/');
        char *dots;
        int step = 1;
        int lo;
        int hi;
        int y;

        count++;
        if (slash != NULL) {
            *slash = '\0';
            if (!parse_uint(slash + 1, &step) || step <= 0) {
                diag_set(diag, "invalid calendar year step");
                return false;
            }
        }
        dots = strstr(tok, "..");
        if (strcmp(tok, "*") == 0) {
            lo = CAL_YEAR_MIN;
            hi = CAL_YEAR_MAX;
            if (slash == NULL) {
                *any = true;
            }
        } else if (dots != NULL) {
            *dots = '\0';
            if (!parse_uint(tok, &lo) || !parse_uint(dots + 2, &hi) || lo > hi) {
                diag_set(diag, "invalid calendar year range");
                return false;
            }
        } else if (slash != NULL) {
            if (!parse_uint(tok, &lo)) {
                diag_set(diag, "invalid calendar year");
                return false;
            }
            hi = CAL_YEAR_MAX;
        } else {
            if (!parse_uint(tok, &lo)) {
                diag_set(diag, "invalid calendar year");
                return false;
            }
            hi = lo;
        }
        if (lo < CAL_YEAR_MIN || hi > CAL_YEAR_MAX) {
            diag_set(diag, "calendar year out of range");
            return false;
        }
        for (y = lo; y <= hi; y += step) {
            year_set(bits, y);
        }
    }
    return count > 0;
}

static bool parse_date(const char *text, nx_calendar *cal, nx_unit_diag *diag)
{
    char buf[NX_TIMER_CAL_MAX];
    char *first;
    char *second;
    uint64_t mbits = 0;
    uint64_t dbits = 0;
    bool yany = false;
    bool many = false;
    bool dany = false;

    if (strlen(text) >= sizeof(buf)) {
        diag_set(diag, "oversized calendar date");
        return false;
    }
    (void)snprintf(buf, sizeof(buf), "%s", text);
    first = strchr(buf, '-');
    if (first == NULL) {
        diag_set(diag, "calendar date needs YYYY-MM-DD");
        return false;
    }
    *first = '\0';
    second = strchr(first + 1, '-');
    if (second == NULL) {
        diag_set(diag, "calendar date needs YYYY-MM-DD");
        return false;
    }
    *second = '\0';
    if (!parse_year_field(buf, cal->years, &yany, diag) ||
        !parse_field(first + 1, 1, 12, &mbits, &many, diag, "month")) {
        return false;
    }
    if (strcmp(second + 1, "last") == 0 || strcmp(second + 1, "~") == 0) {
        cal->last_day = true;
        dany = false;
        dbits = 0;
    } else if (!parse_field(second + 1, 1, 31, &dbits, &dany, diag, "day")) {
        return false;
    }
    cal->any_year = yany;
    cal->months = (uint32_t)mbits;
    cal->any_month = many;
    cal->days = (uint32_t)dbits;
    cal->any_day = dany;
    if (!yany) {
        int y;
        int lo = -1;
        int hi = -1;
        for (y = CAL_YEAR_MIN; y <= CAL_YEAR_MAX; y++) {
            if (year_bit(cal->years, y)) {
                if (lo < 0) {
                    lo = y;
                }
                hi = y;
            }
        }
        cal->year_start = lo;
        cal->year_end = hi;
        cal->year_step = 1;
        if (lo >= 0 && lo == hi) {
            cal->year = lo;
        }
    }
    {
        int month;
        int year_for_feb = 2000; /* any-year February permits leap day */
        if (!cal->any_year && cal->year > 0) {
            year_for_feb = cal->year;
        }
        if (!cal->any_day) {
            for (month = 1; month <= 12; month++) {
                int max_day;
                int day;
                if ((cal->months & (1u << month)) == 0) {
                    continue;
                }
                if (month == 2) {
                    max_day = ((year_for_feb % 4 == 0 && year_for_feb % 100 != 0) ||
                               year_for_feb % 400 == 0) ? 29 : 28;
                } else {
                    static const int dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
                    max_day = dim[month - 1];
                }
                for (day = 1; day <= 31; day++) {
                    if ((cal->days & (1u << day)) != 0 && day > max_day) {
                        diag_set(diag, "calendar day does not exist in the selected month/year");
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

static bool parse_time(const char *text, nx_calendar *cal, nx_unit_diag *diag)
{
    char buf[NX_TIMER_CAL_MAX];
    char *first;
    char *second;
    uint64_t hbits = 0;
    uint64_t mbits = 0;
    uint64_t sbits = 0;
    bool hany = false;
    bool many = false;
    bool sany = false;
    int single;

    if (strlen(text) >= sizeof(buf)) {
        diag_set(diag, "oversized calendar time");
        return false;
    }
    (void)snprintf(buf, sizeof(buf), "%s", text);
    first = strchr(buf, ':');
    if (first == NULL) {
        diag_set(diag, "calendar time needs HH:MM");
        return false;
    }
    *first = '\0';
    second = strchr(first + 1, ':');
    if (second != NULL) {
        *second = '\0';
    }
    if (!parse_field(buf, 0, 23, &hbits, &hany, diag, "hour") ||
        !parse_field(first + 1, 0, 59, &mbits, &many, diag, "minute")) {
        return false;
    }
    if (second != NULL) {
        if (!parse_field(second + 1, 0, 59, &sbits, &sany, diag, "second")) {
            return false;
        }
    } else {
        sbits = 1;
    }
    cal->hours = (uint32_t)hbits;
    cal->any_hour = hany;
    cal->minutes = mbits;
    cal->any_minute = many;
    cal->seconds = sbits;
    cal->any_second = sany;
    if (one_bit(hbits, 0, &single)) {
        cal->hour = single;
    }
    if (one_bit(mbits, 0, &single)) {
        cal->minute = single;
    }
    if (one_bit(sbits, 0, &single)) {
        cal->second = single;
    }
    return true;
}

static bool looks_like_weekday(const char *s)
{
    return isalpha((unsigned char)s[0]) != 0 && strchr(s, '-') == NULL;
}

nx_error nx_calendar_parse(const char *text, nx_calendar *calendar, nx_unit_diag *diag)
{
    char buf[NX_TIMER_CAL_MAX];
    char *save = NULL;
    char *tok;
    char *weekday = NULL;
    char *date = NULL;
    char *time = NULL;
    char *tz = NULL;
    bool have_time = false;
    bool fixed_date = false;
    size_t len;

    if (text == NULL || calendar == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(calendar, 0, sizeof(*calendar));
    (void)snprintf(buf, sizeof(buf), "%s", text);
    {
        char *s = buf;
        char *end;
        while (isspace((unsigned char)*s)) {
            s++;
        }
        end = s + strlen(s);
        while (end > s && isspace((unsigned char)end[-1])) {
            end--;
        }
        *end = '\0';
        len = (size_t)(end - s);
        if (len == 0 || len >= sizeof(buf)) {
            diag_set(diag, "empty or oversized OnCalendar");
            return NX_ERR_PARSE;
        }
        memmove(buf, s, len + 1);
    }
    if (nx_calendar_set_shorthand(buf, calendar)) {
        return NX_OK;
    }
    for (tok = strtok_r(buf, " \t", &save); tok != NULL; tok = strtok_r(NULL, " \t", &save)) {
        if (strcmp(tok, "UTC") == 0) {
            if (tz != NULL) {
                diag_set(diag, "duplicate OnCalendar timezone");
                return NX_ERR_PARSE;
            }
            tz = tok;
        } else if (weekday == NULL && looks_like_weekday(tok)) {
            weekday = tok;
        } else if (date == NULL && strchr(tok, '-') != NULL) {
            date = tok;
        } else if (!have_time && strchr(tok, ':') != NULL) {
            time = tok;
            have_time = true;
        } else if (time != NULL) {
            diag_set(diag, "unsupported OnCalendar timezone (only UTC is supported)");
            return NX_ERR_PARSE;
        } else {
            diag_set(diag, "unsupported OnCalendar syntax");
            return NX_ERR_PARSE;
        }
    }
    if (time == NULL && date == NULL && weekday == NULL) {
        diag_set(diag, "empty OnCalendar expression");
        return NX_ERR_PARSE;
    }
    calendar->kind = NX_CALENDAR_CUSTOM;
    if (date == NULL) {
        if (!nx_calendar_set_shorthand("daily", calendar)) {
            return NX_ERR_PARSE;
        }
        calendar->any_day = true;
        calendar->any_month = true;
        calendar->any_year = true;
        calendar->days = 0xfffffffeu;
        calendar->months = 0x1ffe;
    } else {
        if (!parse_date(date, calendar, diag)) {
            return NX_ERR_PARSE;
        }
        fixed_date = !calendar->any_year;
    }
    if (time == NULL && date == NULL) {
        (void)nx_calendar_set_shorthand("daily", calendar);
    }
    if (time != NULL && !parse_time(time, calendar, diag)) {
        return NX_ERR_PARSE;
    }
    if (weekday != NULL && !parse_weekdays(weekday, calendar, diag)) {
        return NX_ERR_PARSE;
    }
    if (tz != NULL) {
        calendar->utc = true;
    }
    if (date != NULL && time == NULL) {
        calendar->hours = 1;
        calendar->minutes = 1;
        calendar->seconds = 1;
        calendar->any_hour = false;
        calendar->any_minute = false;
        calendar->any_second = false;
    }
    if (weekday != NULL) {
        calendar->kind = NX_CALENDAR_CUSTOM;
    } else if (fixed_date && weekday == NULL && !calendar->any_hour && !calendar->any_minute &&
               !calendar->any_second) {
        calendar->kind = NX_CALENDAR_DATE_TIME;
    } else if (weekday == NULL && date != NULL && strcmp(date, "*-*-*") == 0 &&
               !calendar->any_hour && !calendar->any_minute && !calendar->any_second &&
               calendar->hour >= 0) {
        calendar->kind = NX_CALENDAR_TIME_OF_DAY;
    }
    return NX_OK;
}
