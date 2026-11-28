/* RESERVED - see include/nexora/pid1/shutdown.h. Nothing is powered off. */
#include "nexora/pid1/shutdown.h"

nx_error nx_pid1_shutdown_request(nx_pid1_shutdown_mode mode, unsigned timeout_ms)
{
    (void)mode;
    (void)timeout_ms;
    return NX_ERR_UNSUPPORTED;
}
