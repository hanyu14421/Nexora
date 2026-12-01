#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    nx_activation stale;
    ssize_t origin[NX_SOCKET_MAX];
} reload_state;

static void set_error(nx_activation *act, const char *message, nx_unit_diag *diag)
{
    (void)snprintf(act->last_error, sizeof(act->last_error), "%s", message);
    if (diag != NULL) {
        diag->line = 0;
        (void)snprintf(diag->message, sizeof(diag->message), "%s", message);
    }
}

static bool same_unit(const nx_socket_unit *a, const nx_socket_unit *b)
{
    return memcmp(a, b, sizeof(*a)) == 0;
}

static size_t find_unit(const nx_activation *act, const char *name)
{
    size_t i;

    for (i = 0; i < act->unit_count; i++) {
        if (strcmp(act->units[i].name, name) == 0) {
            return i;
        }
    }
    return NX_SOCKET_INDEX_NONE;
}

static void restore_transfers(nx_activation *old, nx_activation *next, reload_state *state)
{
    size_t i;

    for (i = 0; i < next->socket_count; i++) {
        if (state->origin[i] < 0) {
            continue;
        }
        old->sockets[state->origin[i]] = next->sockets[i];
        next->sockets[i].fd = -1;
        next->sockets[i].owns_path = false;
        next->sockets[i].path_identity_valid = false;
        next->sockets[i].unix_path[0] = '\0';
        next->sockets[i].event_source = NULL;
        next->sockets[i].state = NX_SOCKET_STATE_STOPPED;
    }
}

static void neutralise_runtime(nx_socket_runtime *rt)
{
    rt->fd = -1;
    rt->owns_path = false;
    rt->path_identity_valid = false;
    rt->unix_path[0] = '\0';
    rt->event_source = NULL;
    rt->state = NX_SOCKET_STATE_STOPPED;
}

static bool snapshot_total_ok(const nx_activation *act)
{
    size_t i;
    size_t total = 0;

    for (i = 0; i < act->unit_count; i++) {
        total += act->units[i].endpoint_count;
    }
    return total <= NX_SOCKET_MAX;
}

/* Build a temporary activation object containing only the old endpoints that
 * are no longer retained, so close() unlinks exactly those paths/symlinks. */
static void build_stale(const nx_activation *old, const bool *transferred,
                        reload_state *state)
{
    size_t i;

    nx_activation_init(&state->stale);
    state->stale.unit_count = old->unit_count;
    for (i = 0; i < old->unit_count; i++) {
        state->stale.units[i] = old->units[i];
    }
    for (i = 0; i < old->socket_count; i++) {
        if (transferred[i]) {
            continue;
        }
        state->stale.sockets[state->stale.socket_count++] = old->sockets[i];
    }
}

nx_error nx_activation_reload(nx_activation *act, const char *dir, nx_unit_diag *diag)
{
    nx_activation next;
    reload_state state;
    bool retained[NX_SOCKET_UNIT_MAX] = {false};
    bool transferred[NX_SOCKET_MAX] = {false};
    nx_event_loop *loop;
    nx_activation_event_fn cb;
    void *user;
    nx_error err;
    size_t i;

    if (act == NULL || dir == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (!act->prepared) {
        set_error(act, "cannot reload an activation object that is not prepared", diag);
        return NX_ERR_CONFLICT;
    }
    if (act->cleanup_pending) {
        set_error(act, "cannot reload while activation cleanup is pending", diag);
        return NX_ERR_CONFLICT;
    }
    memset(&state, 0, sizeof(state));
    for (i = 0; i < NX_SOCKET_MAX; i++) {
        state.origin[i] = -1;
    }
    /* Parse into a fresh object: a malformed file leaves the live listener set
     * completely untouched. */
    err = nx_activation_load_dir(&next, dir, diag);
    if (err != NX_OK) {
        set_error(act, "socket reload rejected: configuration parse failed", diag);
        return err;
    }
    if (!snapshot_total_ok(&next)) {
        set_error(act, "socket reload rejected: listener count exceeds NX_SOCKET_MAX", diag);
        return NX_ERR_PARSE;
    }
    for (i = 0; i < next.unit_count; i++) {
        size_t old_index = find_unit(act, next.units[i].name);
        if (old_index != NX_SOCKET_INDEX_NONE &&
            same_unit(&act->units[old_index], &next.units[i])) {
            retained[i] = true;
        }
    }
    loop = act->event_loop;
    cb = act->event_cb;
    user = act->event_user;
    /* Retained endpoints keep their descriptors, so their nx-event sources
     * must be detached before the runtime structs are copied into `next`. */
    nx_activation_detach_event(act);
    err = nx_activation_prepare_selected(&next, retained);
    if (err != NX_OK) {
        set_error(act, "socket reload rejected: new listener bind failed; old listeners kept",
                  diag);
        if (loop != NULL) {
            (void)nx_activation_attach_event(act, loop, cb, user);
        }
        return err;
    }
    /* Copy unchanged endpoints after bind, never before: a bind failure must
     * only close descriptors created by this reload, not the live set. */
    for (i = 0; i < act->socket_count; i++) {
        nx_socket_runtime *old_rt = &act->sockets[i];
        size_t old_unit = old_rt->unit_index;
        size_t new_unit;
        nx_socket_runtime *rt;

        if (old_unit >= act->unit_count) {
            continue;
        }
        new_unit = find_unit(&next, act->units[old_unit].name);
        if (new_unit == NX_SOCKET_INDEX_NONE || !retained[new_unit]) {
            continue;
        }
        if (next.socket_count >= NX_SOCKET_MAX) {
            set_error(act, "socket reload rejected: listener count exceeds NX_SOCKET_MAX",
                      diag);
            restore_transfers(act, &next, &state);
            (void)nx_activation_close(&next);
            if (loop != NULL) {
                (void)nx_activation_attach_event(act, loop, cb, user);
            }
            return NX_ERR_CONFLICT;
        }
        rt = &next.sockets[next.socket_count];
        *rt = *old_rt;
        rt->unit_index = new_unit;
        rt->event_source = NULL;
        if (next.socket_generation < rt->generation) {
            next.socket_generation = rt->generation;
        }
        state.origin[next.socket_count] = (ssize_t)i;
        transferred[i] = true;
        neutralise_runtime(old_rt);
        next.socket_count++;
    }
    if (loop != NULL) {
        err = nx_activation_attach_event(&next, loop, cb, act);
        if (err != NX_OK) {
            restore_transfers(act, &next, &state);
            (void)nx_activation_close(&next);
            set_error(act, "socket reload rejected: event registration failed; old listeners kept",
                      diag);
            (void)nx_activation_attach_event(act, loop, cb, user);
            return err;
        }
    }
    /* Commit point: no operation above this line can invalidate the old set. */
    build_stale(act, transferred, &state);
    err = nx_activation_close(&state.stale);
    act->unit_count = next.unit_count;
    for (i = 0; i < next.unit_count; i++) {
        act->units[i] = next.units[i];
    }
    act->socket_count = next.socket_count;
    for (i = 0; i < next.socket_count; i++) {
        act->sockets[i] = next.sockets[i];
    }
    act->socket_generation = next.socket_generation;
    act->prepared = true;
    act->cleanup_pending = false;
    act->event_loop = next.event_loop;
    act->event_cb = next.event_cb;
    act->event_user = next.event_user;
    if (act->poll_cursor >= act->socket_count) {
        act->poll_cursor = 0;
    }
    /* Ownership moved to act; never let the local temporary close the fds. */
    for (i = 0; i < next.socket_count; i++) {
        next.sockets[i].fd = -1;
        next.sockets[i].owns_path = false;
    }
    next.socket_count = 0;
    if (err != NX_OK) {
        set_error(act, "socket reload committed, but closing removed listeners failed", diag);
        return NX_ERR_IO;
    }
    act->last_error[0] = '\0';
    if (diag != NULL) {
        diag->line = 0;
        diag->message[0] = '\0';
    }
    return NX_OK;
}
