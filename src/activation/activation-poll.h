/* poll(2) timeout conversion shared by activation poll loops. */
#ifndef NEXORA_ACTIVATION_POLL_H
#define NEXORA_ACTIVATION_POLL_H

#include <limits.h>

/* timeout_ms is unsigned at the API boundary, but poll(2) takes int. A plain
 * cast turns values above INT_MAX into a negative (infinite) timeout. Clamp
 * instead: a very large request still means "wait up to INT_MAX ms". */
static inline int nx_activation_poll_timeout(unsigned timeout_ms)
{
    return timeout_ms > (unsigned)INT_MAX ? INT_MAX : (int)timeout_ms;
}

#endif
