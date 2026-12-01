#ifndef NEXORA_RUNTIME_INTERNAL_H
#define NEXORA_RUNTIME_INTERNAL_H

#include "nexora/runtime/runtime.h"

void nx_runtime_event_hook(void *ctx, const nx_event *event);
void nx_runtime_emit(nx_runtime *runtime, nx_event_type type, const char *module,
                     const char *unit, nx_error result, const char *message);
void nx_runtime_activation_step(nx_runtime *runtime);
void runtime_activation_cb(nx_activation_request *request, nx_error error, void *user);
unsigned nx_runtime_process_activation(nx_runtime *runtime);
nx_error nx_runtime_run_socket_exec(nx_runtime *runtime, nx_socket_exec_phase phase);
/* Translate the Manager's authoritative handler count into per-endpoint
 * Accept=yes backpressure. Called after manager poll and after starting a
 * connection so a full handler set stops accept immediately. */
void nx_runtime_update_accept_backpressure(nx_runtime *runtime);
nx_error nx_runtime_ipc_reload_sockets_request(void *ctx);
nx_error nx_runtime_register_prepared(nx_runtime *runtime);

#endif
