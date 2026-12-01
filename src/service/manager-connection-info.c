#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>
#include <string.h>

size_t nx_manager_connection_count(const nx_manager *mgr)
{
    size_t i;
    size_t count = 0;

    if (mgr == NULL) {
        return 0;
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        if (mgr->instances[i].active) {
            count++;
        }
    }
    return count;
}

size_t nx_manager_connection_count_service(const nx_manager *mgr, const char *service)
{
    size_t i;
    size_t count = 0;

    if (mgr == NULL || service == NULL) {
        return 0;
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        const nx_instance *inst = &mgr->instances[i];

        if (inst->active && strcmp(inst->service, service) == 0) {
            count++;
        }
    }
    return count;
}

size_t nx_manager_connection_count_socket(const nx_manager *mgr, const char *service,
                                          const char *socket_name)
{
    size_t i;
    size_t count = 0;

    if (mgr == NULL || service == NULL || socket_name == NULL || socket_name[0] == '\0') {
        return 0;
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        const nx_instance *inst = &mgr->instances[i];

        if (inst->active && strcmp(inst->service, service) == 0 &&
            strcmp(inst->connection.socket_name, socket_name) == 0) {
            count++;
        }
    }
    return count;
}

bool nx_manager_connection_at(const nx_manager *mgr, size_t index, nx_connection_info *out)
{
    const nx_instance *inst;

    if (mgr == NULL || out == NULL || index >= NX_INSTANCE_MAX) {
        return false;
    }
    inst = &mgr->instances[index];
    if (!inst->active) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    (void)snprintf(out->id, sizeof(out->id), "%s", inst->instance_id);
    (void)snprintf(out->name, sizeof(out->name), "%s", inst->name);
    (void)snprintf(out->service, sizeof(out->service), "%s", inst->service);
    (void)snprintf(out->socket, sizeof(out->socket), "%s", inst->connection.socket_name);
    (void)snprintf(out->peer, sizeof(out->peer), "%s", inst->connection.peer);
    out->socket_generation = inst->connection.socket_generation;
    out->state = nx_lifecycle_state(&inst->life);
    out->has_proc = inst->has_proc;
    out->pid = inst->has_proc ? inst->proc.pid : 0;
    out->started_ms = inst->started_ms;
    out->state_since_ms = inst->state_since_ms;
    out->last_exit_code = inst->last_exit_code;
    out->last_signal = inst->last_signal;
    out->max_handlers = inst->connection.max_handlers;
    out->max_handlers_per_source = inst->connection.max_handlers_per_source;
    out->restart_pending = inst->restart_pending;
    return true;
}
