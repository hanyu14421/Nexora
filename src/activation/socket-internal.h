/* Internal socket runtime helpers shared with the import path. */
#ifndef NEXORA_ACTIVATION_SOCKET_INTERNAL_H
#define NEXORA_ACTIVATION_SOCKET_INTERNAL_H

#include "nexora/activation/socket.h"

/* Reserve the next runtime slot and copy the unit's delivery policy. */
nx_socket_runtime *nx_socket_reserve(nx_activation *act, const nx_socket_unit *unit);
/* Attach an already acquired descriptor to the runtime. Validates socket
 * type/listening state, records the bound address, applies Accept=yes
 * nonblocking and takes ownership on success. On failure the caller still
 * owns fd. */
/* Test-only fault injection seam. Not part of the public activation API:
 * production callers cannot disable the CLOEXEC/nonblocking invariants. */
typedef bool (*nx_socket_flag_hook)(int fd, bool cloexec);
void nx_socket_set_flag_hook(nx_socket_flag_hook hook);

nx_error nx_socket_attach(nx_activation *act, const nx_socket_unit *unit,
                          nx_socket_source source, int fd, bool owns_path,
                          const char *owned_unix_path, nx_socket_runtime *rt);

#endif
