/* Accept=yes connection objects: read-only snapshots owned by the Service
 * Manager. A connection is a transient handler, not a loaded Unit. */
#ifndef NEXORA_SERVICE_CONNECTION_H
#define NEXORA_SERVICE_CONNECTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "nexora/common/activation.h"
#include "nexora/service/state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char id[32]; /* stable per-manager connection sequence */
    char name[128];
    char service[NX_ACTIVATION_SERVICE_MAX];
    char socket[NX_ACTIVATION_NAME_MAX]; /* origin endpoint, may be empty */
    char peer[NX_ACTIVATION_PEER_MAX];
    uint64_t socket_generation;
    nx_service_state state;
    bool has_proc;
    pid_t pid;
    uint64_t started_ms;
    uint64_t state_since_ms;
    int last_exit_code;
    int last_signal;
    unsigned max_handlers;
    unsigned max_handlers_per_source;
    bool restart_pending;
} nx_connection_info;

struct nx_manager;

size_t nx_manager_connection_count(const struct nx_manager *mgr);
size_t nx_manager_connection_count_service(const struct nx_manager *mgr,
                                           const char *service);
size_t nx_manager_connection_count_socket(const struct nx_manager *mgr,
                                          const char *service, const char *socket_name);
/* Snapshot by instance slot index (0..NX_INSTANCE_MAX-1). Returns false when
 * the slot is inactive or out of range. */
bool nx_manager_connection_at(const struct nx_manager *mgr, size_t index,
                              nx_connection_info *out);

#ifdef __cplusplus
}
#endif
#endif
