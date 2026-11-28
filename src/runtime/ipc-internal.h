#ifndef NEXORA_RUNTIME_IPC_INTERNAL_H
#define NEXORA_RUNTIME_IPC_INTERNAL_H

#include "nexora/runtime/ipc.h"

bool nx_ipc_appendf(nx_ipc_client *client, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
void nx_ipc_sanitize(char *dst, size_t cap, const char *src);
void nx_ipc_handle_command(nx_ipc_server *ipc, nx_ipc_client *client, char *line);

#endif /* NEXORA_RUNTIME_IPC_INTERNAL_H */
