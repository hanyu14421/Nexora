#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <stdio.h>
#include <unistd.h>

static nx_error start_service_packet(nx_manager *mgr, const nx_activation_packet *packet,
                                     bool async_start)
{
    nx_service *svc;
    size_t i;
    nx_error err;

    if (packet->fd_count > NX_ACTIVATION_FD_MAX) {
        nx_activation_packet_close((nx_activation_packet *)packet);
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < packet->fd_count; i++) {
        if (packet->fds[i] < 0) {
            nx_activation_packet_close((nx_activation_packet *)packet);
            return NX_ERR_INVALID_ARGUMENT;
        }
    }
    svc = nx_mgr_find_service(mgr, packet->service);
    if (svc == NULL) {
        nx_activation_packet_close((nx_activation_packet *)packet);
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "unknown unit '%s'",
                       packet->service);
        return NX_ERR_NOT_FOUND;
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING || nx_lifecycle_state(&svc->life) == NX_SERVICE_STARTING) {
        nx_activation_packet_close((nx_activation_packet *)packet);
        return NX_OK;
    }
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_STOPPING || svc->activation.fd_count > 0) {
        nx_activation_packet_close((nx_activation_packet *)packet);
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error),
                       "unit '%s' is busy and cannot accept activation", packet->service);
        return NX_ERR_CONFLICT;
    }
    svc->activation = *packet; /* ownership moves to the service */
    svc->activation.kind = NX_ACTIVATION_SERVICE;
    err = async_start
              ? nx_manager_start_runtime_async(mgr, packet->service, NX_ACTIVATION_SOCKET)
              : nx_manager_start_from(mgr, packet->service, NX_ACTIVATION_SOCKET);
    if (!async_start || err != NX_OK) {
        /* Synchronous start_one() consumed the packet on a successful spawn.
         * An async job owns it until spawn; an early enqueue failure leaves it
         * here and must close it. */
        nx_mgr_clear_activation(svc);
    }
    return err;
}

nx_error nx_manager_start_activation(nx_manager *mgr, const nx_activation_packet *packet)
{
    if (packet == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr == NULL) {
        nx_activation_packet_close((nx_activation_packet *)packet);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (packet->kind == NX_ACTIVATION_SERVICE) {
        return start_service_packet(mgr, packet, false);
    }
    if (packet->kind == NX_ACTIVATION_CONNECTION) {
        return nx_mgr_start_connection_packet(mgr, packet);
    }
    nx_activation_packet_close((nx_activation_packet *)packet);
    return NX_ERR_INVALID_ARGUMENT;
}

nx_error nx_manager_start_activation_async(nx_manager *mgr,
                                           const nx_activation_packet *packet)
{
    if (packet == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (mgr == NULL) {
        nx_activation_packet_close((nx_activation_packet *)packet);
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (packet->kind == NX_ACTIVATION_SERVICE) {
        return start_service_packet(mgr, packet, true);
    }
    /* Connection handlers spawn synchronously inside the manager;
     * nx_mgr_start_connection_packet() is already bounded by the spawn path. */
    if (packet->kind == NX_ACTIVATION_CONNECTION) {
        return nx_mgr_start_connection_packet(mgr, packet);
    }
    nx_activation_packet_close((nx_activation_packet *)packet);
    return NX_ERR_INVALID_ARGUMENT;
}
