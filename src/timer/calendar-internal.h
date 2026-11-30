#ifndef NEXORA_TIMER_CALENDAR_INTERNAL_H
#define NEXORA_TIMER_CALENDAR_INTERNAL_H

#include "nexora/timer/timer.h"

bool nx_calendar_set_shorthand(const char *s, nx_calendar *cal);

/* True when the selected year/month/day masks contain at least one real date.
 * Any-year selections use 2000 as the leap-year representative. This both
 * validates parsed dates and lets nx_calendar_next() fail fast on corrupt
 * public structs instead of scanning to year 2200. */
bool nx_calendar_selection_possible(const nx_calendar *cal);

#endif
