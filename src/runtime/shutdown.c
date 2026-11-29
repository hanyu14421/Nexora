#define _POSIX_C_SOURCE 200809L

#include "shutdown-internal.h"

#include <stdio.h>
#include <string.h>

#include "nexora/runtime/runtime.h"

nx_error nx_runtime_request_shutdown(nx_runtime *runtime, const char *action)
{
    const char *requested = action;

    if (runtime == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!runtime->started || runtime->stopping) {
        return NX_ERR_CONFLICT;
    }
    if (runtime->shutdown_requested) {
        return NX_ERR_CONFLICT;
    }
    if (requested == NULL || requested[0] == '\0') {
        requested = "poweroff";
    }
    if (strcmp(requested, "poweroff") != 0 && strcmp(requested, "reboot") != 0 &&
        strcmp(requested, "halt") != 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    (void)snprintf(runtime->shutdown_action, sizeof(runtime->shutdown_action), "%s",
                   requested);
    runtime->shutdown_requested = true;
    /* An explicit shutdown wins over an in-progress recovery transaction.
     * The manager will stop the recovery unit with every other unit. */
    if (runtime->recovery_active) {
        runtime->recovery_active = false;
        runtime->recovery_done = true;
    }
    return NX_OK;
}

nx_error nx_runtime_ipc_shutdown_request(const char *action, void *ctx)
{
    return nx_runtime_request_shutdown(ctx, action);
}
