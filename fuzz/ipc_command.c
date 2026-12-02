#include "ipc-internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static nx_error reject_shutdown(const char *action, void *ctx)
{
    (void)action;
    (void)ctx;
    return NX_ERR_UNSUPPORTED;
}

static nx_error reject_recovery(const char *reason, void *ctx)
{
    (void)reason;
    (void)ctx;
    return NX_ERR_UNSUPPORTED;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_ipc_server ipc;
    nx_ipc_client client;
    nx_manager manager;
    nx_activation activation;
    nx_timers timers;
    nx_event_bus events;
    char line[NX_IPC_LINE_MAX];
    size_t length = size < sizeof(line) - 1u ? size : sizeof(line) - 1u;

    nx_manager_init(&manager);
    nx_activation_init(&activation);
    nx_timers_init(&timers);
    nx_event_bus_init(&events);
    nx_ipc_init(&ipc);
    ipc.manager = &manager;
    ipc.activation = &activation;
    ipc.timers = &timers;
    ipc.events = &events;
    ipc.shutdown_request = reject_shutdown;
    ipc.recovery_request = reject_recovery;

    memset(&client, 0, sizeof(client));
    client.active = true;
    client.fd = -1;
    if (length != 0) memcpy(line, data, length);
    line[length] = '\0';

    /* No listener, peer credentials, process spawn or lifecycle action is
     * reachable: mutating callbacks are deliberately fail-closed. */
    nx_ipc_handle_command(&ipc, &client, line);
    if (client.out_len >= sizeof(client.out) || !client.active) __builtin_trap();
    return 0;
}
