/* Internal socket runtime helpers shared with the import path. */
#ifndef NEXORA_ACTIVATION_SOCKET_INTERNAL_H
#define NEXORA_ACTIVATION_SOCKET_INTERNAL_H

#include "nexora/activation/socket.h"

/* Reserve the next runtime slot and copy the unit's delivery policy.
 * Allocates a fresh non-zero generation for the endpoint and records its
 * stable (unit_index, endpoint_index) identity. */
nx_socket_runtime *nx_socket_reserve(nx_activation *act, const nx_socket_unit *unit,
                                     size_t unit_index, size_t endpoint_index);
/* Attach an already acquired descriptor to the runtime. Validates socket
 * type/listening state, records the bound address, applies Accept=yes
 * nonblocking and takes ownership on success. On failure the caller still
 * owns fd. */
/* Test-only fault injection seam. Not part of the public activation API:
 * production callers cannot disable the CLOEXEC/nonblocking invariants. */
typedef bool (*nx_socket_flag_hook)(int fd, bool cloexec);
void nx_socket_set_flag_hook(nx_socket_flag_hook hook);
/* Test-only accept seam: the hook returns -1 with errno set to inject
 * EMFILE/ENFILE and other accept failures deterministically. */
typedef int (*nx_socket_accept_hook)(int fd);
void nx_socket_set_accept_hook(nx_socket_accept_hook hook);
/* Apply CLOEXEC through the test seam; shared by attach and dup handoff. */
bool nx_socket_set_cloexec(int fd);

/* Pathname ownership by inode identity: the runtime records dev/ino of the
 * node bind() created, so chmod/unlink never act on a replacement. */
bool nx_socket_path_is_owned(const char *path, const nx_socket_runtime *rt);
int nx_socket_chmod_owned(const char *path, mode_t mode, nx_socket_runtime *rt);
int nx_socket_unlink_owned(const char *path, nx_socket_runtime *rt);

nx_error nx_socket_attach(nx_activation *act, const nx_socket_unit *unit,
                          nx_socket_source source, int fd, bool owns_path,
                          const char *owned_unix_path, nx_socket_runtime *rt);

/* Move the endpoint to FAILED and publish the same text on both the
 * endpoint and the activation object. Callers format the message. */
void nx_socket_fail(nx_activation *act, nx_socket_runtime *rt, const char *message);

#endif
