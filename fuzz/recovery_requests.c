#include "nexora/runtime/runtime.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_runtime runtime;
    size_t i;

    memset(&runtime, 0, sizeof(runtime));
    (void)snprintf(runtime.recovery_unit, sizeof(runtime.recovery_unit), "rescue.service");

    for (i = 0; i < size; i++) {
        bool old_requested;
        bool old_attempted;
        bool old_shutdown;
        bool old_stopping;
        nx_error expected;
        nx_error actual;
        char reason[128];

        runtime.shutdown_requested = (data[i] & 1u) != 0;
        runtime.stopping = (data[i] & 2u) != 0;
        runtime.recovery_requested = (data[i] & 4u) != 0;
        runtime.recovery_attempted = (data[i] & 8u) != 0;
        if ((data[i] & 16u) != 0) runtime.recovery_unit[0] = '\0';
        else (void)snprintf(runtime.recovery_unit, sizeof(runtime.recovery_unit),
                            "rescue.service");

        old_requested = runtime.recovery_requested;
        old_attempted = runtime.recovery_attempted;
        old_shutdown = runtime.shutdown_requested;
        old_stopping = runtime.stopping;
        (void)snprintf(reason, sizeof(reason), "fuzz-reason-%u", (unsigned)data[i]);

        if (runtime.recovery_unit[0] == '\0') expected = NX_ERR_UNSUPPORTED;
        else if (old_shutdown || old_stopping || old_requested || old_attempted)
            expected = NX_ERR_CONFLICT;
        else expected = NX_OK;

        actual = nx_runtime_request_recovery(&runtime, reason);
        if (actual != expected) __builtin_trap();
        if (actual != NX_OK &&
            (runtime.recovery_requested != old_requested ||
             runtime.recovery_attempted != old_attempted ||
             runtime.shutdown_requested != old_shutdown ||
             runtime.stopping != old_stopping)) __builtin_trap();
        if (actual == NX_OK &&
            (!runtime.recovery_requested ||
             strcmp(runtime.recovery_reason, reason) != 0)) __builtin_trap();
        if (memchr(runtime.recovery_reason, '\0', sizeof(runtime.recovery_reason)) == NULL)
            __builtin_trap();
    }
    return 0;
}
