#define _POSIX_C_SOURCE 200809L

#include "harness.h"

#include "nexora/timer/timer.h"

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
    NX_RUN(nx_test_corrupt_calendar_fails_fast);
    NX_TEST_END();
}
