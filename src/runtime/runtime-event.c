#include "runtime-internal.h"

#include <stdio.h>
#include <string.h>

void nx_runtime_event_hook(void *ctx, const nx_event *event)
{
    nx_runtime *runtime = ctx;

    if (runtime == NULL || event == NULL) {
        return;
    }
    (void)nx_event_bus_publish(&runtime->events, *event);
    (void)nx_event_bus_publish(&runtime->log_events, *event);
}
void nx_runtime_emit(nx_runtime *runtime, nx_event_type type, const char *module,
                     const char *unit, nx_error result, const char *message)
{
    nx_event event;

    memset(&event, 0, sizeof(event));
    event.type = type;
    (void)snprintf(event.module, sizeof(event.module), "%s", module);
    (void)snprintf(event.unit, sizeof(event.unit), "%s", unit == NULL ? "" : unit);
    event.result = result;
    event.request_id = nx_manager_request_id(&runtime->manager);
    if (message != NULL) {
        (void)snprintf(event.message, sizeof(event.message), "%s", message);
    }
    (void)nx_event_bus_publish(&runtime->events, event);
    (void)nx_event_bus_publish(&runtime->log_events, event);
}

