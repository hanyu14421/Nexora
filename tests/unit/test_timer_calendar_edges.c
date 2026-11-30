#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include "nexora/timer/timer.h"

#include <stdint.h>
#include <string.h>

static void nx_test_calendar_day_selection(void)
{
    nx_calendar cal;
    nx_unit_diag diag;

    /* A day may exist in at least one selected month, not every month. */
    NX_CHECK_INT(nx_calendar_parse("*-*-31 00:00:00", &cal, &diag), NX_OK);
    NX_CHECK_INT(nx_calendar_parse("2023-*-31 00:00:00", &cal, &diag), NX_OK);
    NX_CHECK_INT(nx_calendar_parse("2024..2028-02-29 00:00:00", &cal, &diag), NX_OK);

    /* No selected year is a leap year, so this can never fire. */
    NX_CHECK_INT(nx_calendar_parse("2025..2027-02-29 00:00:00", &cal, &diag), NX_ERR_PARSE);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "day") != NULL);

    /* April has no 31st. */
    NX_CHECK_INT(nx_calendar_parse("2023-04-31 00:00:00", &cal, &diag), NX_ERR_PARSE);
}

static void nx_test_corrupt_time_masks_fail_fast(void)
{
    nx_calendar base;
    nx_calendar cal;
    nx_unit_diag diag;
    time_t after = (time_t)1700000000;

    NX_CHECK_INT(nx_calendar_parse("*-*-* 00:00:00 UTC", &base, &diag), NX_OK);

    cal = base;
    cal.hours = 1u << 31; /* no valid hour bit 0..23 */
    NX_CHECK_INT(nx_calendar_next(&cal, after), (time_t)-1);

    cal = base;
    cal.minutes = 1ULL << 60; /* no valid minute bit 0..59 */
    NX_CHECK_INT(nx_calendar_next(&cal, after), (time_t)-1);

    cal = base;
    cal.seconds = 1ULL << 63; /* no valid second bit 0..59 */
    NX_CHECK_INT(nx_calendar_next(&cal, after), (time_t)-1);

    cal = base;
    cal.any_weekday = false;
    cal.weekdays = 0x80; /* no valid weekday bit 0..6 */
    NX_CHECK_INT(nx_calendar_next(&cal, after), (time_t)-1);

    /* A fixed-year calendar with an out-of-range end must fail closed instead
     * of allowing utc_next()/local_next() to scan toward INT_MAX. */
    NX_CHECK_INT(nx_calendar_parse("2023-01-01 00:00:00 UTC", &cal, &diag), NX_OK);
    cal.year_end = INT32_MAX;
    NX_CHECK_INT(nx_calendar_next(&cal, after), (time_t)-1);
}

static void nx_test_calendar_extreme_after_terminates(void)
{
    nx_calendar cal;
    nx_unit_diag diag;

    NX_CHECK_INT(nx_calendar_parse("*-*-* 00:00:00 UTC", &cal, &diag), NX_OK);

    /* Before the supported epoch, the search clamps to 1970 rather than
     * walking backwards through an arbitrary range. */
    NX_CHECK_INT(nx_calendar_next(&cal, (time_t)-1), (time_t)0);

    if (sizeof(time_t) >= 8) {
        /* civil_from_days() must reject years beyond the supported horizon
         * before narrowing them to int. */
        NX_CHECK_INT(nx_calendar_next(&cal, (time_t)INT64_MAX), (time_t)-1);
        NX_CHECK_INT(nx_calendar_next(&cal, (time_t)INT64_MIN), (time_t)0);
    }
}

static void nx_test_corrupt_calendar_fails_fast(void)
{
    nx_calendar cal;
    nx_unit_diag diag;
    time_t after = (time_t)1700000000;

    NX_CHECK_INT(nx_calendar_parse("*-*-31 00:00:00", &cal, &diag), NX_OK);
    /* Simulate a caller-constructed calendar whose masks are individually
     * non-empty but can never match: April with day 31. */
    cal.any_month = false;
    cal.months = 1u << 4;
    cal.any_day = false;
    cal.days = 1u << 31;
    NX_CHECK_INT(nx_calendar_next(&cal, after), (time_t)-1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_calendar_day_selection);
    NX_RUN(nx_test_corrupt_time_masks_fail_fast);
    NX_RUN(nx_test_calendar_extreme_after_terminates);
    NX_RUN(nx_test_corrupt_calendar_fails_fast);
    NX_TEST_END();
}
