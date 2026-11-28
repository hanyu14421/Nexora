#define _POSIX_C_SOURCE 200809L

#include "nexora/common/activation.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

nx_fd_plan nx_fd_plan_from_packet(const nx_activation_packet *packet)
{
    nx_fd_plan plan;
    size_t i;

    memset(&plan, 0, sizeof(plan));
    if (packet == NULL || packet->fd_count > NX_ACTIVATION_FD_MAX) {
        return plan;
    }
    for (i = 0; i < packet->fd_count; i++) {
        nx_fd_binding *b = &plan.bindings[i];
        b->source_fd = packet->fds[i];
        b->name[0] = '\0';
        if (packet->kind == NX_ACTIVATION_SERVICE) {
            b->target_fd = 3 + (int)i;
            b->listen = true;
        } else if (packet->layout == NX_FD_LAYOUT_S6) {
            b->target_fd = 0;
            b->listen = false;
        } else {
            b->target_fd = 3;
            b->listen = true;
        }
        if (i < NX_ACTIVATION_FD_MAX) {
            (void)snprintf(b->name, sizeof(b->name), "%s",
                           packet->names[i][0] == '\0' ? "activation" : packet->names[i]);
        }
    }
    plan.count = packet->fd_count;
    for (i = 0; i < plan.count; i++) {
        if (plan.bindings[i].listen) {
            plan.listen_count++;
        }
    }
    plan.export_env = plan.listen_count > 0;
    return plan;
}

void nx_activation_packet_close(nx_activation_packet *packet)
{
    size_t i;
    if (packet == NULL) {
        return;
    }
    for (i = 0; i < packet->fd_count && i < NX_ACTIVATION_FD_MAX; i++) {
        if (packet->fds[i] >= 0) {
            close(packet->fds[i]);
            packet->fds[i] = -1;
        }
    }
    packet->fd_count = 0;
}
