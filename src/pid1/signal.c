/* RESERVED - see include/nexora/pid1/signal.h. No handler is installed. */
#include "nexora/pid1/signal.h"

nx_error nx_pid1_signal_install(void)
{
    return NX_ERR_UNSUPPORTED;
}

nx_error nx_pid1_signal_forward_request(const nx_pid1_signal_forward *request)
{
    (void)request;
    return NX_ERR_UNSUPPORTED;
}
