#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <stdio.h>
#include <string.h>

static nx_socket_runtime *find_runtime(nx_activation *act, nx_event_source *source)
{
    size_t i;

    for (i = 0; i < act->socket_count; i++) {
        if (act->sockets[i].event_source == source) {
            return &act->sockets[i];
        }
    }
    return NULL;
}

void nx_socket_event_disable(nx_socket_runtime *rt)
{
    if (rt != NULL && rt->event_source != NULL) {
        (void)nx_event_disable(rt->event_source);
    }
}

void nx_socket_event_enable(nx_socket_runtime *rt)
{
    if (rt != NULL && rt->event_source != NULL) {
        (void)nx_event_enable(rt->event_source);
    }
}

static int activation_io_cb(nx_event_source *source, int fd, unsigned revents, void *user)
{
    nx_activation *act = user;
    nx_socket_runtime *rt = find_runtime(act, source);
    nx_activation_request request;
    bool ready = false;
    nx_error err;

    (void)fd;
    if (rt == NULL) {
        return NX_EVENT_CONTINUE;
    }
    if ((revents & (NX_EVENT_ERROR | NX_EVENT_HANGUP)) != 0) {
        char message[160];

        (void)snprintf(message, sizeof(message), "socket '%s' event reports error/hangup",
                       rt->name);
        nx_socket_fail(act, rt, message);
        nx_socket_event_disable(rt);
        act->event_cb(NULL, NX_ERR_IO, act->event_user);
        return NX_EVENT_CONTINUE;
    }
    if ((revents & NX_EVENT_READ) == 0 || rt->state != NX_SOCKET_STATE_LISTENING ||
        !rt->armed) {
        return NX_EVENT_CONTINUE;
    }
    memset(&request, 0, sizeof(request));
    err = nx_socket_endpoint_request(act, (size_t)(rt - act->sockets), &request, &ready);
    if (err != NX_OK) {
        act->event_cb(NULL, err, act->event_user);
    } else if (ready) {
        act->event_cb(&request, NX_OK, act->event_user);
    }
    return NX_EVENT_CONTINUE;
}

static void detach_sources(nx_activation *act)
{
    size_t i;

    for (i = 0; i < act->socket_count; i++) {
        if (act->sockets[i].event_source != NULL) {
            nx_event_source_free(act->sockets[i].event_source);
            act->sockets[i].event_source = NULL;
        }
        act->event_sources[i] = NULL;
    }
}

nx_error nx_socket_attach_event(nx_activation *act, nx_event_loop *loop,
                                nx_activation_event_fn cb, void *user,
                                nx_activation *event_owner)
{
    size_t i;

    if (act == NULL || loop == NULL || cb == NULL || event_owner == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!act->prepared) {
        (void)snprintf(act->last_error, sizeof(act->last_error),
                       "cannot attach events before prepare");
        return NX_ERR_CONFLICT;
    }
    if (act->event_loop != NULL) {
        (void)snprintf(act->last_error, sizeof(act->last_error),
                       "activation already attached to an event loop");
        return NX_ERR_CONFLICT;
    }
    for (i = 0; i < act->socket_count; i++) {
        nx_socket_runtime *rt = &act->sockets[i];
        nx_event_source *source;

        if (rt->state != NX_SOCKET_STATE_LISTENING || rt->fd < 0) {
            continue;
        }
        source = nx_event_add_io(loop, rt->fd, NX_EVENT_READ, 0, activation_io_cb,
                                 event_owner);
        if (source == NULL) {
            detach_sources(act);
            (void)snprintf(act->last_error, sizeof(act->last_error),
                           "cannot register endpoint '%s' with event loop", rt->name);
            return NX_ERR_IO;
        }
        rt->event_source = source;
        act->event_sources[i] = source;
    }
    act->event_loop = loop;
    act->event_cb = cb;
    act->event_user = user;
    return NX_OK;
}

nx_error nx_activation_attach_event(nx_activation *act, nx_event_loop *loop,
                                    nx_activation_event_fn cb, void *user)
{
    return nx_socket_attach_event(act, loop, cb, user, act);
}

void nx_activation_detach_event(nx_activation *act)
{
    if (act == NULL) {
        return;
    }
    detach_sources(act);
    act->event_loop = NULL;
    act->event_cb = NULL;
    act->event_user = NULL;
}
