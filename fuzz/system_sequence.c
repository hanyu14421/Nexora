#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "nexora/event/event.h"
#include "nexora/service/event.h"
#include "nexora/service/state.h"
#include "manager_internal.h"
#include "timer-internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define NX_SYSTEM_FUZZ_MAX_INPUT 4096u
#define NX_SYSTEM_FUZZ_MAX_TRANSITIONS 512u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    nx_manager *manager;
    nx_event_bus *bus;
    nx_start_request_token token;
    unsigned callbacks;
    bool callback_failed;
} system_event_context;

static void system_socket_event(nx_activation_packet *request, nx_error error, void *user)
{
    system_event_context *ctx = user;

    if (ctx == NULL || ctx->manager == NULL || ctx->bus == NULL) {
        if (request != NULL) {
            nx_activation_packet_close(request);
        }
        return;
    }
    if (error != NX_OK || request == NULL || request->fd_count == 0 ||
        request->fd_count > NX_ACTIVATION_FD_MAX) {
        ctx->callback_failed = true;
        if (request != NULL) {
            nx_activation_packet_close(request);
        }
        return;
    }

    /* Socket readiness is now observable by the Manager token consumer.
     * The synthetic pending record uses the production bounded ledger; no
     * service process is spawned by this harness. */
    nx_mgr_tokens_job_terminal(ctx->manager, 1u, NX_OK);
    if (nx_manager_start_request_ack(ctx->manager, &ctx->token) != NX_OK) {
        ctx->callback_failed = true;
    }
    {
        nx_start_request_status status;
        if (nx_manager_start_request_query(ctx->manager, &ctx->token, &status, NULL) != NX_OK ||
            status != NX_START_REQUEST_ACKED) {
            ctx->callback_failed = true;
        }
    }
    {
        nx_event event;
        memset(&event, 0, sizeof(event));
        event.type = NX_EVENT_STATE;
        event.timestamp_ms = (uint64_t)ctx->callbacks + 1u;
        event.old_state = NX_SERVICE_STARTING;
        event.new_state = NX_SERVICE_RUNNING;
        (void)snprintf(event.unit, sizeof(event.unit), "fuzz.socket.service");
        (void)snprintf(event.message, sizeof(event.message), "socket activation delivered");
        if (!nx_event_bus_publish(ctx->bus, event)) {
            ctx->callback_failed = true;
        }
    }
    ctx->callbacks++;
    nx_activation_packet_close(request);
}

static int make_client(unsigned port)
{
    struct sockaddr_in address;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);

    if (fd < 0) {
        return -1;
    }
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons((uint16_t)port);
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static void publish_state(nx_event_bus *bus, nx_service_state from,
                          nx_service_state to, uint64_t now_ms)
{
    nx_event event;

    memset(&event, 0, sizeof(event));
    event.type = NX_EVENT_STATE;
    event.timestamp_ms = now_ms;
    event.old_state = from;
    event.new_state = to;
    (void)snprintf(event.unit, sizeof(event.unit), "fuzz.system.service");
    (void)snprintf(event.message, sizeof(event.message), "lifecycle transition");
    if (!nx_event_bus_publish(bus, event)) {
        __builtin_trap();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_manager manager;
    nx_timer_producer_ref producer;
    nx_start_request_token token;
    nx_start_request_status token_status = NX_START_REQUEST_UNKNOWN;
    nx_activation activation;
    nx_socket_unit socket_unit;
    nx_event_loop *loop = NULL;
    nx_event_bus bus;
    nx_lifecycle lifecycle;
    nx_timer_unit timer_unit;
    nx_timer_runtime timer_runtime;
    nx_service_transition transitions[NX_SYSTEM_FUZZ_MAX_TRANSITIONS];
    nx_service_state expected_state = NX_SERVICE_STOPPED;
    uint64_t expected_active_due = 0;
    uint64_t expected_inactive_due = 0;
    uint64_t expected_active_ms = 0;
    uint64_t expected_inactive_ms = 0;
    bool active_observed = false;
    bool active_scheduled = false;
    bool inactive_scheduled = false;
    bool socket_attempted = false;
    bool producer_closed = false;
    size_t transition_count = 0;
    size_t i;
    uint64_t now_ms = 1;
    int client_fd = -1;
    bool manager_ready = false;
    bool activation_ready = false;
    system_event_context event_context;

    if (data == NULL || size > NX_SYSTEM_FUZZ_MAX_INPUT) {
        return 0;
    }

    memset(&manager, 0, sizeof(manager));
    memset(&producer, 0, sizeof(producer));
    memset(&token, 0, sizeof(token));
    memset(&activation, 0, sizeof(activation));
    memset(&socket_unit, 0, sizeof(socket_unit));
    memset(&timer_unit, 0, sizeof(timer_unit));
    memset(&timer_runtime, 0, sizeof(timer_runtime));
    memset(&event_context, 0, sizeof(event_context));
    nx_event_bus_init(&bus);
    nx_lifecycle_init(&lifecycle, expected_state, 0, "fuzz-system-init");

    nx_manager_init(&manager);
    manager_ready = true;
    if (nx_manager_register_timer_producer(&manager, "fuzz-system.timer",
                                           &producer) != NX_OK) {
        goto cleanup;
    }

    /* Seed one pending request in the production Manager ledger. The Socket
     * callback completes it; subsequent input operations query, ACK, or close
     * the producer generation. No process/job scheduler is started. */
    manager.start_requests[0].active = true;
    manager.start_requests[0].token.producer = producer;
    manager.start_requests[0].token.request_seq = 1u;
    manager.start_requests[0].state = NX_TOKEN_PENDING;
    manager.start_requests[0].job_id = 1u;
    manager.start_requests[0].disposition = NX_START_CREATED;
    token.producer = producer;
    token.request_seq = 1u;

    event_context.manager = &manager;
    event_context.bus = &bus;
    event_context.token = token;

    nx_activation_init(&activation);
    (void)snprintf(socket_unit.name, sizeof(socket_unit.name), "fuzz-system.socket");
    (void)snprintf(socket_unit.service, sizeof(socket_unit.service),
                   "fuzz-system.service");
    socket_unit.backlog = 4u;
    socket_unit.endpoint_count = 1u;
    socket_unit.endpoints[0].source = NX_SOCKET_SOURCE_BIND;
    socket_unit.endpoints[0].kind = NX_SOCKET_KIND_STREAM;
    (void)snprintf(socket_unit.endpoints[0].address,
                   sizeof(socket_unit.endpoints[0].address), "127.0.0.1:0");
    activation.units[0] = socket_unit;
    activation.unit_count = 1u;
    if (nx_activation_prepare(&activation) != NX_OK) {
        goto cleanup;
    }
    activation_ready = true;
    loop = nx_event_new();
    if (loop == NULL ||
        nx_activation_attach_event(&activation, loop, system_socket_event,
                                   &event_context) != NX_OK) {
        goto cleanup;
    }

    timer_unit.accuracy_us = 0;
    timer_unit.trigger_count = 2u;
    timer_unit.triggers[0].kind = NX_TIMER_TRIGGER_UNIT_ACTIVE;
    timer_unit.triggers[0].offset_us = 3000000ULL;
    timer_unit.triggers[1].kind = NX_TIMER_TRIGGER_UNIT_INACTIVE;
    timer_unit.triggers[1].offset_us = 5000000ULL;

    for (i = 0; i < size; i++, now_ms++) {
        unsigned op = data[i] & 7u;

        if (op <= 4u) {
            nx_service_state requested = (nx_service_state)op;
            bool allowed = nx_service_transition_allowed(expected_state, requested);
            bool accepted = nx_lifecycle_transition(&lifecycle, requested, now_ms,
                                                     "fuzz-system-transition");
            if (accepted != allowed) {
                __builtin_trap();
            }
            if (allowed) {
                nx_service_transition *transition;
                if (transition_count >= NX_SYSTEM_FUZZ_MAX_TRANSITIONS) {
                    break;
                }
                transition = &transitions[transition_count++];
                transition->seq = (uint64_t)transition_count;
                transition->at_ms = now_ms;
                transition->from = expected_state;
                transition->to = requested;
                publish_state(&bus, expected_state, requested, now_ms);
                expected_state = requested;
            }
        } else if (op == 5u && !socket_attempted) {
            const nx_socket_runtime *runtime =
                nx_activation_find(&activation, socket_unit.name);
            socket_attempted = true;
            if (runtime != NULL && runtime->port != 0u) {
                client_fd = make_client(runtime->port);
                if (client_fd >= 0) {
                    (void)nx_event_run(loop, 100);
                }
            }
        } else if (op == 6u) {
            nx_error query_error = nx_manager_start_request_query(
                &manager, &token, &token_status, NULL);
            if (query_error != NX_OK) {
                __builtin_trap();
            }
            if (token_status == NX_START_REQUEST_SUCCEEDED ||
                token_status == NX_START_REQUEST_FAILED) {
                (void)nx_manager_start_request_ack(&manager, &token);
            }
        } else if (op == 7u && !producer_closed) {
            if (nx_manager_timer_producers_close(&manager, &producer, 1u) != NX_OK) {
                __builtin_trap();
            }
            producer_closed = true;
            token_status = NX_START_REQUEST_UNKNOWN;
            if (nx_manager_start_request_query(&manager, &token, &token_status,
                                               NULL) != NX_OK ||
                (token_status != NX_START_REQUEST_ABANDONED &&
                 token_status != NX_START_REQUEST_ACKED)) {
                __builtin_trap();
            }
        }
    }

    /* Feed the exact generated lifecycle history to the production Timer
     * transition consumer. This checks the cross-module event history rather
     * than merely fuzzing Timer's parser or isolated arithmetic. */
    nx_timer_apply_transitions(&timer_unit, &timer_runtime, transitions,
                               transition_count, 0u, 0u,
                               (now_ms + 2u) * 10000ULL);
    for (i = 0; i < transition_count; i++) {
        const nx_service_transition *transition = &transitions[i];
        if (transition->to == NX_SERVICE_RUNNING) {
            active_observed = true;
            active_scheduled = true;
            expected_active_ms = transition->at_ms;
            expected_active_due = transition->at_ms * 1000ULL +
                                  timer_unit.triggers[0].offset_us;
        } else if (transition->to == NX_SERVICE_STOPPED ||
                   transition->to == NX_SERVICE_FAILED) {
            expected_inactive_ms = transition->at_ms;
            if (active_observed) {
                inactive_scheduled = true;
                expected_inactive_due = transition->at_ms * 1000ULL +
                                        timer_unit.triggers[1].offset_us;
                active_observed = false;
            }
        }
    }
    if (timer_runtime.active_observed != active_observed ||
        timer_runtime.observed_active_ms != expected_active_ms ||
        timer_runtime.observed_inactive_ms != expected_inactive_ms ||
        timer_runtime.triggers[0].scheduled != active_scheduled ||
        timer_runtime.triggers[1].scheduled != inactive_scheduled ||
        (active_scheduled && timer_runtime.triggers[0].due != expected_active_due) ||
        (inactive_scheduled &&
         timer_runtime.triggers[1].due != expected_inactive_due)) {
        __builtin_trap();
    }

    if (event_context.callback_failed) {
        __builtin_trap();
    }
    if (event_context.callbacks != 0u) {
        nx_start_request_status final_status;
        if (nx_manager_start_request_query(&manager, &token, &final_status,
                                           NULL) != NX_OK ||
            (final_status != NX_START_REQUEST_ACKED &&
             final_status != NX_START_REQUEST_STALE)) {
            __builtin_trap();
        }
    }

cleanup:
    if (client_fd >= 0) {
        (void)close(client_fd);
    }
    if (activation_ready) {
        (void)nx_activation_close(&activation);
    }
    if (loop != NULL) {
        nx_event_free(loop);
    }
    if (manager_ready) {
        if (!producer_closed) {
            (void)nx_manager_timer_producers_close(&manager, &producer, 1u);
        }
        (void)nx_manager_shutdown(&manager);
    }
    return 0;
}
