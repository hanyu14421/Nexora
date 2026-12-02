#include "nexora/timer/timer.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char expression[NX_TIMER_CAL_MAX];
    nx_calendar calendar;
    nx_unit_diag diag;
    time_t after = (time_t)946684800;
    size_t i;

    if (size == 0 || size >= sizeof(expression)) return 0;
    for (i = 0; i < size; i++) {
        expression[i] = (char)data[i];
    }
    expression[size] = '\0';

    if (nx_calendar_parse(expression, &calendar, &diag) == NX_OK) {
        /* Exercise the production next-occurrence search with deterministic
         * anchors; no wall clock, timezone mutation or sleeps are involved. */
        (void)nx_calendar_next(&calendar, after);
        (void)nx_calendar_next(&calendar, after + (time_t)86400 * 31);
    }
    return 0;
}
