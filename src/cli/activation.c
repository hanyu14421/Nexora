#define _POSIX_C_SOURCE 200809L

#include "frontends.h"
#include "nexora/activation/socket.h"
#include "nexora/service/manager.h"

#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void usage(const char *argv0)
{
    (void)fprintf(stderr, "usage: %s <unit-dir>\n"
                          "Loads *.service and *.socket, listens first, then starts a service on\n"
                          "the first readiness event. Accept=yes starts one managed handler per\n"
                          "connection using the descriptor layout in the packet. Foreground only;\n"
                          "SIGINT/SIGTERM stops all.\n",
                  argv0);
}

static void rearm_idle_services(nx_activation *act, nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < act->unit_count; i++) {
        nx_service_state state = nx_manager_state(mgr, act->units[i].service);
        if (state == NX_SERVICE_STOPPED || state == NX_SERVICE_FAILED) {
            nx_activation_rearm(act, act->units[i].service);
        }
    }
}

static void update_accept_backpressure(nx_activation *act, nx_manager *mgr)
{
    size_t i;

    for (i = 0; i < act->socket_count; i++) {
        const nx_socket_runtime *rt = &act->sockets[i];
        if (!rt->accept) {
            continue;
        }
        bool full = nx_manager_instance_count_service(mgr, rt->service) >= rt->max_connections;
        /* Manager process count is the authoritative handler ledger. Apply it
         * to this endpoint only, so same-named endpoints do not move together. */
        (void)nx_activation_set_backpressure_endpoint(act, i, rt->generation, full);
    }
}

static void print_listeners(const nx_activation *act)
{
    size_t i;

    for (i = 0; i < act->socket_count; i++) {
        const nx_socket_runtime *rt = &act->sockets[i];
        if (rt->unix_path[0] != '\0') {
            (void)printf("listen %-12s service=%-12s state=%-9s unix=%s\n", rt->name,
                         rt->service, nx_socket_state_name(rt->state), rt->unix_path);
        } else {
            (void)printf("listen %-12s service=%-12s state=%-9s port=%u type=%s\n", rt->name,
                         rt->service, nx_socket_state_name(rt->state), rt->port,
                         rt->datagram ? "udp" : "tcp");
        }
    }
}

int nx_activation_cli(int argc, char **argv)
{
    nx_manager mgr;
    nx_activation act;
    nx_unit_diag diag;
    struct sigaction sa;
    nx_error err;
    const char *dir;

    if (argc != 2) {
        usage(argv[0]);
        return 2;
    }
    dir = argv[1];
    nx_manager_init(&mgr);
    nx_activation_init(&act);
    err = nx_manager_load_dir(&mgr, dir, &diag);
    if (err != NX_OK) {
        (void)fprintf(stderr, "service load failed: %s (line %d)\n", nx_unit_diag_message(&diag),
                      diag.line);
        return 1;
    }
    err = nx_activation_load_dir(&act, dir, &diag);
    if (err != NX_OK) {
        (void)fprintf(stderr, "socket load failed: %s (line %d)\n", nx_unit_diag_message(&diag),
                      diag.line);
        return 1;
    }
    err = nx_activation_prepare(&act);
    if (err != NX_OK) {
        (void)fprintf(stderr, "socket prepare failed: %s\n", nx_activation_error(&act));
        return 1;
    }
    print_listeners(&act);
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    while (!g_stop) {
        nx_activation_request req;
        bool ready = false;

        (void)nx_manager_poll(&mgr, 0);
        rearm_idle_services(&act, &mgr);
        update_accept_backpressure(&act, &mgr);
        err = nx_activation_wait(&act, 100, &req, &ready);
        if (err != NX_OK) {
            (void)fprintf(stderr, "activation wait failed: %s\n", nx_activation_error(&act));
            break;
        }
        if (!ready) {
            continue;
        }
        err = nx_manager_start_activation(&mgr, &req);
        if (err != NX_OK) {
            (void)fprintf(stderr, "activation of '%s' failed: %s (%s)\n", req.service,
                          nx_error_name(err), nx_manager_error_message(&mgr));
            continue;
        }
        if (req.kind == NX_ACTIVATION_CONNECTION) {
            (void)printf("accepted %s layout=%s active_handlers=%zu\n", req.service,
                         req.layout == NX_FD_LAYOUT_S6 ? "s6" : "systemd",
                         nx_manager_instance_count(&mgr));
        } else {
            (void)printf("activated %s fds=%zu layout=%s state=%s\n", req.service, req.fd_count,
                         req.layout == NX_FD_LAYOUT_S6 ? "s6" : "systemd",
                         nx_service_state_name(nx_manager_state(&mgr, req.service)));
        }
    }
    nx_activation_close(&act);
    (void)nx_manager_shutdown(&mgr);
    return 0;
}

#ifdef NX_FRONTEND_STANDALONE
int main(int argc, char **argv)
{
    return nx_activation_cli(argc, argv);
}
#endif
