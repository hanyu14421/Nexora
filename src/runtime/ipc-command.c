#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "ipc-internal.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void service_key(const char *name, char *buf, size_t cap)
{
    size_t len;

    (void)snprintf(buf, cap, "%s", name);
    len = strlen(buf);
    if (len > 8u && strcmp(buf + len - 8u, ".service") == 0) {
        buf[len - 8u] = '\0';
    } else if (len > 7u &&
               (strcmp(buf + len - 7u, ".socket") == 0 ||
                strcmp(buf + len - 7u, ".timer") == 0)) {
        buf[len - 7u] = '\0';
    }
}

static bool suffix_is(const char *name, const char *suffix)
{
    size_t len = strlen(name);
    size_t slen = strlen(suffix);

    return len > slen && strcmp(name + len - slen, suffix) == 0;
}

static nx_socket_runtime *find_socket(nx_ipc_server *ipc, const char *name)
{
    size_t i;

    if (ipc == NULL || ipc->activation == NULL) {
        return NULL;
    }
    for (i = 0; i < ipc->activation->socket_count; i++) {
        if (strcmp(ipc->activation->sockets[i].name, name) == 0) {
            return &ipc->activation->sockets[i];
        }
    }
    return NULL;
}

static nx_timer_unit *find_timer(nx_ipc_server *ipc, const char *name)
{
    size_t i;

    if (ipc == NULL || ipc->timers == NULL) {
        return NULL;
    }
    for (i = 0; i < ipc->timers->unit_count; i++) {
        if (strcmp(ipc->timers->units[i].name, name) == 0) {
            return &ipc->timers->units[i];
        }
    }
    return NULL;
}

static uint64_t request_id(nx_ipc_server *ipc)
{
    uint64_t id;

    if (ipc->manager == NULL) {
        return 0;
    }
    id = nx_manager_next_request_id(ipc->manager);
    nx_manager_set_request_id(ipc->manager, id);
    return id;
}

static void cmd_list(nx_ipc_server *ipc, nx_ipc_client *client, uint64_t req)
{
    size_t i;

    (void)nx_ipc_appendf(client, "OK list req=%" PRIu64 " services=%zu sockets=%zu timers=%zu\n",
                  req, nx_manager_service_count(ipc->manager),
                  ipc->activation == NULL ? 0 : ipc->activation->socket_count,
                  ipc->timers == NULL ? 0 : ipc->timers->unit_count);
    for (i = 0; i < nx_manager_count(ipc->manager); i++) {
        const nx_service *svc = &ipc->manager->services[i];
        if (svc->prepared) {
            continue;
        }
        (void)nx_ipc_appendf(client, "SVC name=%s state=%s phase=%s explicit=%d\n", svc->unit.name,
                      nx_service_state_name(nx_lifecycle_state(&svc->life)),
                      nx_service_phase_name(nx_service_phase_of(svc)),
                      svc->explicit_active ? 1 : 0);
    }
    if (ipc->activation != NULL) {
        for (i = 0; i < ipc->activation->socket_count; i++) {
            const nx_socket_runtime *rt = &ipc->activation->sockets[i];
            (void)nx_ipc_appendf(client, "SOCKET name=%s service=%s armed=%d fd=%d\n", rt->name,
                          rt->service, rt->armed ? 1 : 0, rt->fd);
        }
    }
    if (ipc->manager != NULL) {
        for (i = 0; i < NX_INSTANCE_MAX; i++) {
            nx_connection_info info;

            if (!nx_manager_connection_at(ipc->manager, i, &info)) {
                continue;
            }
            (void)nx_ipc_appendf(client,
                          "CONN id=%s service=%s socket=%s state=%s pid=%d peer=%s\n",
                          info.id, info.service,
                          info.socket[0] != '\0' ? info.socket : "-",
                          nx_service_state_name(info.state),
                          info.has_proc ? (int)info.pid : 0,
                          info.peer[0] != '\0' ? info.peer : "-");
        }
    }
    if (ipc->timers != NULL) {
        for (i = 0; i < ipc->timers->unit_count; i++) {
            (void)nx_ipc_appendf(client, "TIMER name=%s service=%s persistent=%d\n",
                          ipc->timers->units[i].name, ipc->timers->units[i].service,
                          ipc->timers->units[i].persistent ? 1 : 0);
        }
    }
    (void)nx_ipc_appendf(client, "END req=%" PRIu64 "\n", req);
}

static void cmd_status(nx_ipc_server *ipc, nx_ipc_client *client, const char *name, uint64_t req)
{
    const nx_service *svc;
    nx_socket_runtime *sock;
    nx_timer_unit *timer;
    char key[128];

    if (ipc == NULL) {
        return;
    }
    service_key(name, key, sizeof(key));
    if (suffix_is(name, ".socket")) {
        sock = find_socket(ipc, key);
        if (sock != NULL) {
            goto socket_status;
        }
    }
    if (suffix_is(name, ".timer")) {
        timer = find_timer(ipc, key);
        if (timer != NULL) {
            goto timer_status;
        }
    }
    svc = nx_manager_find_const(ipc->manager, key);
    if (svc != NULL) {
        char reason[NX_LIFECYCLE_REASON_MAX] = "";
        (void)nx_lifecycle_reason(&svc->life, reason, sizeof(reason));
        char clean[NX_EVENT_MESSAGE_MAX];
        nx_ipc_sanitize(clean, sizeof(clean), reason);
        (void)nx_ipc_appendf(client,
                      "OK status req=%" PRIu64 " kind=service unit=%s state=%s phase=%s explicit=%d "
                      "busy=%d pid=%d connections=%zu reason=\"%s\"\n",
                      req, svc->unit.name,
                      nx_service_state_name(nx_lifecycle_state(&svc->life)),
                      nx_service_phase_name(nx_service_phase_of(svc)),
                      svc->explicit_active ? 1 : 0,
                      nx_manager_service_busy(ipc->manager, svc->unit.name) ? 1 : 0,
                      svc->has_proc ? (int)svc->proc.pid : 0,
                      nx_manager_connection_count_service(ipc->manager, svc->unit.name),
                      clean);
        return;
    }
    sock = find_socket(ipc, key);
    if (sock != NULL) {
socket_status:
        {
            char clean[NX_EVENT_MESSAGE_MAX];

            char clean_conn[NX_EVENT_MESSAGE_MAX];
            char clean_pause[NX_EVENT_MESSAGE_MAX];
            size_t active = ipc->manager == NULL
                                ? 0
                                : nx_manager_connection_count_socket(ipc->manager,
                                                                     sock->service, sock->name);

            nx_ipc_sanitize(clean, sizeof(clean), sock->last_error);
            nx_ipc_sanitize(clean_conn, sizeof(clean_conn), sock->last_connection_error);
            nx_ipc_sanitize(clean_pause, sizeof(clean_pause), sock->pause_reason);
            (void)nx_ipc_appendf(client,
                          "OK status req=%" PRIu64 " kind=socket unit=%s service=%s state=%s "
                          "accept=%d armed=%d fd=%d unix=\"%s\" port=%u "
                          "connections=%zu accepted=%" PRIu64 " rejected=%" PRIu64
                          " pause=\"%s\" last_connection_error=\"%s\" last_error=\"%s\"\n",
                          req, sock->name, sock->service, nx_socket_state_name(sock->state),
                          sock->accept ? 1 : 0, sock->armed ? 1 : 0, sock->fd, sock->unix_path,
                          sock->port, active, sock->connections_accepted,
                          sock->connections_rejected, clean_pause, clean_conn, clean);
        }
        return;
    }
    timer = find_timer(ipc, key);
    if (timer != NULL) {
timer_status:
        (void)nx_ipc_appendf(client,
                      "OK status req=%" PRIu64 " kind=timer unit=%s service=%s persistent=%d "
                      "triggers=%zu\n",
                      req, timer->name, timer->service,
                      timer->persistent ? 1 : 0, timer->trigger_count);
        return;
    }
    (void)nx_ipc_appendf(client, "ERR not-found req=%" PRIu64 " unit=%s\n", req, name);
}

static void cmd_control(nx_ipc_server *ipc, nx_ipc_client *client, const char *cmd,
                        const char *name, uint64_t req)
{
    nx_error err;
    const char *verb = "unknown";
    bool async = true;
    char key[128];

    service_key(name, key, sizeof(key));
    if (ipc->manager == NULL) {
        (void)nx_ipc_appendf(client, "ERR unavailable req=%" PRIu64 "\n", req);
        return;
    }
    if (strcmp(cmd, "start") == 0) {
        verb = "start";
        err = nx_manager_start_async(ipc->manager, key, NX_ACTIVATION_EXPLICIT);
    } else if (strcmp(cmd, "stop") == 0) {
        verb = "stop";
        err = nx_manager_stop_async(ipc->manager, key);
    } else if (strcmp(cmd, "restart") == 0) {
        verb = "restart";
        err = nx_manager_restart_async(ipc->manager, key);
    } else if (strcmp(cmd, "reload") == 0) {
        verb = "reload";
        async = false;
        err = nx_manager_reload(ipc->manager, key);
    } else {
        (void)nx_ipc_appendf(client, "ERR bad-command req=%" PRIu64 "\n", req);
        return;
    }
    if (err == NX_OK) {
        /* Control commands return after the request is accepted. A slow
         * scripted start or stop must not run inside nx_ipc_poll(), where it
         * would freeze the runtime's socket/timer/IPC loop. The client waits
         * for the terminal state by polling status; busy tells it whether a
         * job still owns the unit. */
        (void)nx_ipc_appendf(client,
                      "OK %s req=%" PRIu64 " unit=%s state=%s phase=%s async=%d busy=%d "
                      "wait_ms=%" PRIu64 "\n",
                      verb, req, name,
                      nx_service_state_name(nx_manager_state(ipc->manager, key)),
                      nx_service_phase_name(nx_manager_phase(ipc->manager, key)),
                      async ? 1 : 0,
                      nx_manager_service_busy(ipc->manager, key) ? 1 : 0,
                      nx_manager_job_wait_ms(ipc->manager));
    } else {
        char clean[NX_EVENT_MESSAGE_MAX];
        nx_ipc_sanitize(clean, sizeof(clean), nx_manager_error_message(ipc->manager));
        (void)nx_ipc_appendf(client, "ERR %s req=%" PRIu64 " unit=%s result=%s msg=\"%s\"\n", verb,
                      req, name, nx_error_name(err), clean);
    }
}

void nx_ipc_handle_command(nx_ipc_server *ipc, nx_ipc_client *client, char *line)
{
    char *cursor = line;
    char *cmd;
    char *arg = NULL;
    uint64_t req = request_id(ipc);

    while (*cursor != '\0' && isspace((unsigned char)*cursor)) {
        cursor++;
    }
    if (*cursor == '\0') {
        (void)nx_ipc_appendf(client, "ERR empty req=%" PRIu64 "\n", req);
        return;
    }
    cmd = cursor;
    while (*cursor != '\0' && !isspace((unsigned char)*cursor)) {
        cursor++;
    }
    if (*cursor != '\0') {
        *cursor++ = '\0';
        while (*cursor != '\0' && isspace((unsigned char)*cursor)) {
            cursor++;
        }
        arg = cursor;
    }
    if (strcmp(cmd, "hello") == 0) {
        (void)nx_ipc_appendf(client, "OK hello req=%" PRIu64 " proto=%d version=%d\n",
                      req, NX_IPC_VERSION, NX_IPC_VERSION);
    } else if (strcmp(cmd, "ping") == 0) {
        (void)nx_ipc_appendf(client, "OK pong req=%" PRIu64 "\n", req);
    } else if (strcmp(cmd, "list") == 0) {
        cmd_list(ipc, client, req);
    } else if (strcmp(cmd, "status") == 0) {
        if (arg == NULL || arg[0] == '\0') {
            (void)nx_ipc_appendf(client, "ERR missing-unit req=%" PRIu64 "\n", req);
        } else {
            cmd_status(ipc, client, arg, req);
        }
    } else if (strcmp(cmd, "start") == 0 || strcmp(cmd, "stop") == 0 ||
               strcmp(cmd, "restart") == 0 || strcmp(cmd, "reload") == 0) {
        if (arg == NULL || arg[0] == '\0') {
            (void)nx_ipc_appendf(client, "ERR missing-unit req=%" PRIu64 "\n", req);
        } else {
            cmd_control(ipc, client, cmd, arg, req);
        }
    } else if (strcmp(cmd, "reload-sockets") == 0) {
        nx_error err = NX_ERR_UNSUPPORTED;

        if (arg != NULL && arg[0] != '\0') {
            (void)nx_ipc_appendf(client, "ERR reload-sockets req=%" PRIu64
                          " msg=\"does not take an argument\"\n", req);
            return;
        }
        if (ipc->reload_sockets_request != NULL) {
            err = ipc->reload_sockets_request(ipc->reload_sockets_ctx);
        }
        if (err == NX_OK) {
            (void)nx_ipc_appendf(client, "OK reload-sockets req=%" PRIu64 " async=0\n", req);
        } else {
            char clean[NX_EVENT_MESSAGE_MAX];

            nx_ipc_sanitize(clean, sizeof(clean), nx_activation_error(ipc->activation));
            (void)nx_ipc_appendf(client,
                          "ERR reload-sockets req=%" PRIu64 " result=%s msg=\"%s\"\n",
                          req, nx_error_name(err), clean);
        }
    } else if (strcmp(cmd, "shutdown") == 0) {
        const char *action = (arg == NULL || arg[0] == '\0') ? "poweroff" : arg;
        nx_error err = NX_ERR_UNSUPPORTED;

        if (ipc->shutdown_request != NULL) {
            err = ipc->shutdown_request(action, ipc->shutdown_ctx);
        }
        if (err == NX_OK) {
            (void)nx_ipc_appendf(client, "OK shutdown req=%" PRIu64 " action=%s\n", req,
                          action);
        } else {
            (void)nx_ipc_appendf(client,
                          "ERR shutdown req=%" PRIu64 " result=%s action=%s\n", req,
                          nx_error_name(err), action);
        }
    } else if (strcmp(cmd, "recovery") == 0) {
        nx_error err = NX_ERR_UNSUPPORTED;

        if (ipc->recovery_request != NULL) {
            err = ipc->recovery_request(arg, ipc->recovery_ctx);
        }
        if (err == NX_OK) {
            (void)nx_ipc_appendf(client, "OK recovery req=%" PRIu64 "\n", req);
        } else {
            (void)nx_ipc_appendf(client,
                          "ERR recovery req=%" PRIu64 " result=%s\n", req,
                          nx_error_name(err));
        }
    } else if (strcmp(cmd, "subscribe") == 0) {
        uint64_t since = nx_event_bus_latest(ipc->events);
        client->subscribed = true;
        if (arg != NULL && strncmp(arg, "since=", 6) == 0) {
            since = (uint64_t)strtoull(arg + 6, NULL, 10);
        }
        client->last_seq = since;
        (void)nx_ipc_appendf(client, "OK subscribe req=%" PRIu64 " since=%" PRIu64 "\n",
                      req, since);
    } else if (strcmp(cmd, "unsubscribe") == 0) {
        client->subscribed = false;
        (void)nx_ipc_appendf(client, "OK unsubscribe req=%" PRIu64 "\n", req);
    } else if (strcmp(cmd, "quit") == 0) {
        (void)nx_ipc_appendf(client, "OK quit req=%" PRIu64 "\n", req);
        client->close_after_flush = true;
    } else {
        (void)nx_ipc_appendf(client, "ERR bad-command req=%" PRIu64 " cmd=%s\n",
                      req, cmd);
    }
}
