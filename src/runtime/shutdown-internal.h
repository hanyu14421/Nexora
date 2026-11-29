#ifndef NEXORA_RUNTIME_SHUTDOWN_INTERNAL_H
#define NEXORA_RUNTIME_SHUTDOWN_INTERNAL_H

#include "nexora/common/error.h"

/* IPC callback; the runtime loop owns the actual stop. */
nx_error nx_runtime_ipc_shutdown_request(const char *action, void *ctx);

#endif /* NEXORA_RUNTIME_SHUTDOWN_INTERNAL_H */
