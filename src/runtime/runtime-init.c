#define _POSIX_C_SOURCE 200809L

#include "nexora/runtime/runtime.h"

#include <string.h>

void nx_runtime_init(nx_runtime *runtime)
{
    size_t i;

    if (runtime == NULL) {
        return;
    }
    memset(runtime, 0, sizeof(*runtime));
    nx_manager_init(&runtime->manager);
    nx_activation_init(&runtime->activation);
    nx_timers_init(&runtime->timers);
    nx_event_bus_init(&runtime->events);
    nx_event_bus_init(&runtime->log_events);
    nx_log_init(&runtime->log);
    nx_ipc_init(&runtime->ipc);
    for (i = 0; i < NX_UNIT_MAX; i++) {
        runtime->last_state[i] = NX_SERVICE_STOPPED;
    }
}

void nx_runtime_set_log_filter(nx_runtime *runtime, nx_log_level min_level,
                               const char *unit_filter, const char *module_filter)
{
    if (runtime == NULL) {
        return;
    }
    nx_log_set_filter(&runtime->log, min_level, unit_filter, module_filter);
}

size_t nx_runtime_service_count(const nx_runtime *runtime)
{
    return runtime == NULL ? 0 : nx_manager_service_count(&runtime->manager);
}

const char *nx_runtime_error(const nx_runtime *runtime)
{
    return runtime == NULL ? "" : runtime->last_error;
}
