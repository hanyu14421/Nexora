#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <string.h>

static size_t count_service_peer(const nx_manager *mgr, const char *service, const char *peer)
{
    size_t count = 0;
    size_t i;

    if (peer[0] == '\0') {
        return 0;
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        const nx_instance *inst = &mgr->instances[i];

        if (inst->active && strcmp(inst->service, service) == 0 &&
            strcmp(inst->connection.peer, peer) == 0) {
            count++;
        }
    }
    return count;
}

nx_instance *nx_mgr_free_instance_slot(nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        if (!mgr->instances[i].active) {
            return &mgr->instances[i];
        }
    }
    return NULL;
}

int nx_mgr_connection_limit_reason(const nx_manager *mgr, const char *service,
                                   const nx_activation_packet *packet, unsigned limit)
{
    if (nx_manager_instance_count_service(mgr, service) >= limit ||
        nx_manager_instance_count(mgr) >= NX_INSTANCE_MAX) {
        return 1;
    }
    if (packet->max_handlers_per_source != 0 &&
        count_service_peer(mgr, service, packet->peer) >= packet->max_handlers_per_source) {
        return 2;
    }
    return 0;
}
