/* Internal socket runtime helpers shared with the import path. */
#ifndef NEXORA_ACTIVATION_SOCKET_INTERNAL_H
#define NEXORA_ACTIVATION_SOCKET_INTERNAL_H

#include "nexora/activation/socket.h"

/* Attach sources from `act` but pass `event_owner` as the event callback
 * context. Reload uses this while building a temporary activation: the
 * sources move into the live object later, so their context must already
 * point at the live object rather than a stack temporary. */
nx_error nx_socket_attach_event(nx_activation *act, nx_event_loop *loop,
                                nx_activation_event_fn cb, void *user,
                                nx_activation *event_owner);
/* Reserve the next runtime slot and copy the unit's delivery policy.
 * Allocates a fresh non-zero generation for the endpoint and records its
 * stable (unit_index, endpoint_index) identity. */
nx_socket_runtime *nx_socket_reserve(nx_activation *act, const nx_socket_unit *unit,
                                     size_t unit_index, size_t endpoint_index);
/* Bind every endpoint except those marked retained at the flat index
 * unit_index * NX_SOCKET_ENDPOINT_MAX + endpoint_index. Already copied runtime
 * entries are counted toward per-service limits but are not rebound. */
nx_error nx_activation_prepare_selected(nx_activation *act, const bool *retained);
/* Re-apply runtime-only delivery policy to a retained descriptor. Structural
 * socket options are not touched; a unit with those changes must restart. */
nx_error nx_socket_runtime_apply_policy(nx_socket_runtime *rt, const nx_socket_unit *unit);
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
nx_error nx_socket_apply_options(const nx_socket_unit *unit, int fd, int family, int type,
                                 const char *addr, char *err, size_t cap);
int nx_socket_ensure_parent_dirs(const char *path, unsigned mode, char *err, size_t cap);
int nx_socket_chown_owned(const char *path, const nx_socket_unit *unit,
                          nx_socket_runtime *rt, char *err, size_t cap);
int nx_socket_symlinks_create(const nx_socket_unit *unit, const char *target,
                              nx_socket_runtime *rt, char *err, size_t cap);
void nx_socket_symlinks_remove(const nx_socket_unit *unit, const char *target,
                               nx_socket_runtime *rt);
bool nx_socket_path_is_owned(const char *path, const nx_socket_runtime *rt);
int nx_socket_chmod_owned(const char *path, mode_t mode, nx_socket_runtime *rt);
int nx_socket_unlink_owned(const char *path, nx_socket_runtime *rt);

/* Shared accept/dup request builder. Caller has already checked endpoint
 * state, armed and readability. */
nx_error nx_socket_endpoint_request(nx_activation *act, size_t index,
                                    nx_activation_request *req, bool *ready);
/* Event source enable/disable helpers: no-op when the endpoint is not
 * attached to an nx-event loop. */
void nx_socket_event_disable(nx_socket_runtime *rt);
void nx_socket_event_enable(nx_socket_runtime *rt);

nx_error nx_socket_create_fifo(nx_activation *act, const nx_socket_unit *unit, const char *path,
                                nx_socket_runtime *out);
nx_error nx_socket_create_netlink(nx_activation *act, const nx_socket_unit *unit,
                                  const nx_socket_endpoint *endpoint, nx_socket_runtime *out);
nx_error nx_socket_create_special(nx_activation *act, const nx_socket_unit *unit, const char *path,
                                  nx_socket_runtime *out);

nx_error nx_socket_attach(nx_activation *act, const nx_socket_unit *unit,
                          nx_socket_source source, int fd, bool owns_path,
                          const char *owned_unix_path, nx_socket_runtime *rt);

/* Move the endpoint to FAILED and publish the same text on both the
 * endpoint and the activation object. Callers format the message. */
bool nx_socket_trigger_limit_hit(nx_socket_runtime *rt);
void nx_socket_fail(nx_activation *act, nx_socket_runtime *rt, const char *message);

#endif
