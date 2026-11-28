/* RESERVED - see include/nexora/pid1/reaper.h. Nothing is reaped. */
#include "nexora/pid1/reaper.h"

nx_error nx_pid1_reaper_start(void)
{
    return NX_ERR_UNSUPPORTED;
}

nx_error nx_pid1_reap_orphans(size_t *reaped)
{
    (void)reaped;
    return NX_ERR_UNSUPPORTED;
}
