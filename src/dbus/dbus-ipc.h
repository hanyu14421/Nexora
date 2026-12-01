#ifndef NEXORA_DBUS_IPC_H
#define NEXORA_DBUS_IPC_H

#include <stddef.h>

/* Submit one NXIPC/1 request and return every response line up to END.
 * `list` and `subscribe` are multi-line; other commands return one line. */
int nx_dbus_ipc_request(const char *control, const char *request, char *out, size_t cap,
                        char *err, size_t err_cap);

/* Open a persistent `subscribe since=0` connection. The returned descriptor is
 * non-blocking and owned by the caller. Returns -1 on failure. */
int nx_dbus_ipc_subscribe(const char *control, char *err, size_t err_cap);

#endif
