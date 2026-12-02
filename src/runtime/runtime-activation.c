#include "runtime-internal.h"

#include <stdio.h>
#include <string.h>

static void activation_rearm_add(nx_runtime *runtime, const char *service)
{
    for (unsigned i = 0; i < runtime->activation_rearm_count; i++) {
        if (strcmp(runtime->activation_rearm_services[i], service) == 0) {
            return;
        }
    }
    if (runtime->activation_rearm_count >= NX_SOCKET_UNIT_MAX) {
        /* The socket unit cap bounds the number of distinct services too. */
        return;
    }
    (void)snprintf(runtime->activation_rearm_services[runtime->activation_rearm_count],
                   NX_UNIT_NAME_MAX, "%s", service);
    runtime->activation_rearm_count++;
}
void nx_runtime_update_accept_backpressure(nx_runtime *runtime)
{
    size_t i;

    if (runtime == NULL) {
        return;
    }
    for (i = 0; i < runtime->activation.socket_count; i++) {
        nx_socket_runtime *rt = &runtime->activation.sockets[i];
        bool full;

        if (!rt->accept) {
            continue;
        }
        full = nx_manager_instance_count_service(&runtime->manager, rt->service) >=
               rt->max_connections;
        /* Per-endpoint generation check: a reload may have reused the slot. */
        (void)nx_activation_set_backpressure_endpoint(&runtime->activation, i,
                                                      rt->generation, full);
    }
}

void nx_runtime_activation_step(nx_runtime *runtime)
{
    unsigned i = 0;
    while (i < runtime->activation_rearm_count) {
        const char *service = runtime->activation_rearm_services[i];
        nx_service_state state = nx_manager_state(&runtime->manager, service);

        if (state == NX_SERVICE_STARTING || nx_manager_service_busy(&runtime->manager, service)) {
            i++;
            continue;
        }
        /* A successfully started service owns its listener until it exits.
         * Rearming here would keep reporting already-queued connections as
         * fresh activation attempts and consume TriggerLimit burst. Stop/
         * failure is handled by rearm_exited_services(). */
        if (state != NX_SERVICE_RUNNING) {
            nx_activation_rearm(&runtime->activation, service);
        }
        for (unsigned j = i + 1; j < runtime->activation_rearm_count; j++) {
            memcpy(runtime->activation_rearm_services[j - 1],
                   runtime->activation_rearm_services[j], NX_UNIT_NAME_MAX);
        }
        runtime->activation_rearm_count--;
        runtime->activation_rearm_services[runtime->activation_rearm_count][0] = '\0';
    }
}

void runtime_activation_cb(nx_activation_request *request, nx_error error, void *user)
{
    nx_runtime *runtime = user;

    if (error != NX_OK) {
        nx_runtime_emit(runtime, NX_EVENT_ACTIVATION, "socket", NULL, error,
                     nx_activation_error(&runtime->activation));
        return;
    }
    if (request == NULL) {
        return;
    }
    if (runtime->pending_activation_valid) {
        /* The rearm gate normally prevents a second request while one is
         * queued. If it still happens, keep exactly one and drop the newer
         * packet instead of leaking fds into the manager path. */
        nx_activation_packet_close(request);
        return;
    }
    runtime->pending_activation = *request;
    runtime->pending_activation_valid = true;
}

unsigned nx_runtime_process_activation(nx_runtime *runtime)
{
    nx_activation_request request;
    char service[NX_UNIT_NAME_MAX];
    char socket_name[NX_ACTIVATION_NAME_MAX];
    uint64_t socket_generation;
    bool is_connection;
    nx_service_state state;
    nx_error err;

    if (!runtime->pending_activation_valid) {
        return 0;
    }
    request = runtime->pending_activation;
    memset(&runtime->pending_activation, 0, sizeof(runtime->pending_activation));
    runtime->pending_activation_valid = false;
    nx_manager_set_request_id(&runtime->manager, 0);
    (void)snprintf(service, sizeof(service), "%s", request.service);
    (void)snprintf(socket_name, sizeof(socket_name), "%s", request.socket_name);
    socket_generation = request.socket_generation;
    is_connection = request.kind == NX_ACTIVATION_CONNECTION;
    state = nx_manager_state(&runtime->manager, service);
    if (state == NX_SERVICE_RUNNING || state == NX_SERVICE_STARTING) {
        runtime->duplicate_suppressed++;
        nx_activation_packet_close(&request);
        if (is_connection) {
            nx_activation_note_connection_result(&runtime->activation, socket_name,
                                                 socket_generation, false,
                                                 "activation suppressed: unit already active");
        }
        /* Leave the endpoint disarmed while the service is active. Re-arming
         * now would retrigger on the same queued connection, suppress again,
         * and eventually exhaust TriggerLimit. The STOPPED/FAILED transition
         * re-arms the service through rearm_exited_services(). */
        nx_runtime_emit(runtime, NX_EVENT_ACTIVATION, "socket", service, NX_OK,
                     "activation suppressed: unit already active");
        return 0;
    }
    runtime->socket_activations++;
    err = nx_manager_start_activation_async(&runtime->manager, &request);
    if (is_connection) {
        nx_activation_note_connection_result(
            &runtime->activation, socket_name, socket_generation, err == NX_OK,
            err == NX_OK ? NULL : nx_manager_error_message(&runtime->manager));
    }
    nx_runtime_emit(runtime, NX_EVENT_ACTIVATION, "socket", service, err,
                 err == NX_OK ? "socket activation accepted"
                              : nx_manager_error_message(&runtime->manager));
    if (err == NX_OK &&
        nx_manager_state(&runtime->manager, service) != NX_SERVICE_RUNNING) {
        activation_rearm_add(runtime, service);
    } else {
        nx_activation_rearm(&runtime->activation, service);
    }
    return 1;
}


static bool reload_service_exists(const nx_manager *manager, const char *name)
{
    char normalized[NX_UNIT_NAME_MAX];
    size_t len;

    (void)snprintf(normalized, sizeof(normalized), "%s", name);
    len = strlen(normalized);
    if (len > 8 && strcmp(normalized + len - 8, ".service") == 0) {
        normalized[len - 8] = '\0';
    }
    if (nx_manager_find_const(manager, normalized) != NULL) {
        return true;
    }
    {
        char *at = strchr(normalized, '@');
        if (at != NULL) {
            char base[NX_UNIT_NAME_MAX];
            size_t n = (size_t)(at - normalized) + 1;
            if (n < sizeof(base)) {
                memcpy(base, normalized, n);
                base[n] = '\0';
                return nx_manager_find_const(manager, base) != NULL;
            }
        }
    }
    return false;
}

static nx_error reload_links_valid(nx_runtime *runtime, nx_unit_diag *diag)
{
    nx_activation probe;
    nx_error err;
    size_t i;

    nx_activation_init(&probe);
    err = nx_activation_load_dir(&probe, runtime->unit_dir, diag);
    if (err != NX_OK) {
        (void)nx_activation_close(&probe);
        return err;
    }
    for (i = 0; i < probe.unit_count; i++) {
        if (!reload_service_exists(&runtime->manager, probe.units[i].service)) {
            char msg[160];
            (void)snprintf(msg, sizeof(msg),
                           "socket '%s' points at unknown service '%s'",
                           probe.units[i].name, probe.units[i].service);
            (void)snprintf(runtime->last_error, sizeof(runtime->last_error), "%s", msg);
            (void)nx_activation_close(&probe);
            return NX_ERR_NOT_FOUND;
        }
    }
    (void)nx_activation_close(&probe);
    return NX_OK;
}

nx_error nx_runtime_reload_sockets(nx_runtime *runtime)
{
    nx_error err;

    if (runtime == NULL || !runtime->loaded) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    err = reload_links_valid(runtime, &runtime->last_diag);
    if (err != NX_OK) {
        if (runtime->last_error[0] == '\0') {
            (void)snprintf(runtime->last_error, sizeof(runtime->last_error),
                           "socket reload rejected: service link validation failed");
        }
        nx_runtime_emit(runtime, NX_EVENT_OPERATION, "socket", NULL, err,
                     runtime->last_error);
        return err;
    }
    err = nx_activation_reload(&runtime->activation, runtime->unit_dir, &runtime->last_diag);
    if (err != NX_OK) {
        (void)snprintf(runtime->last_error, sizeof(runtime->last_error), "%s",
                       nx_activation_error(&runtime->activation));
        nx_runtime_emit(runtime, NX_EVENT_OPERATION, "socket", NULL, err,
                     runtime->last_error);
        return err;
    }
    nx_runtime_emit(runtime, NX_EVENT_OPERATION, "socket", NULL, NX_OK,
                 "socket configuration reloaded");
    return NX_OK;
}

nx_error nx_runtime_ipc_reload_sockets_request(void *ctx)
{
    return nx_runtime_reload_sockets((nx_runtime *)ctx);
}
