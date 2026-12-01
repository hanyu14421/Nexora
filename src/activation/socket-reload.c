#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    nx_activation stale;
    ssize_t origin[NX_SOCKET_MAX];
    nx_socket_runtime old_runtime[NX_SOCKET_MAX];
} reload_state;

static void set_error(nx_activation *act, const char *message, nx_unit_diag *diag)
{
    (void)snprintf(act->last_error, sizeof(act->last_error), "%s", message);
    if (diag != NULL) {
        diag->line = 0;
        (void)snprintf(diag->message, sizeof(diag->message), "%s", message);
    }
}

static bool same_endpoint(const nx_socket_endpoint *a, const nx_socket_endpoint *b)
{
    return a->source == b->source && a->kind == b->kind &&
           strcmp(a->address, b->address) == 0 &&
           strcmp(a->provider, b->provider) == 0 &&
           strcmp(a->provider_id, b->provider_id) == 0 &&
           a->netlink_family == b->netlink_family &&
           a->netlink_groups == b->netlink_groups;
}

static size_t find_endpoint(const nx_socket_unit *unit, const nx_socket_endpoint *endpoint)
{
    size_t j;

    for (j = 0; j < unit->endpoint_count; j++) {
        if (same_endpoint(&unit->endpoints[j], endpoint)) {
            return j;
        }
    }
    return NX_SOCKET_INDEX_NONE;
}

/* Two units whose descriptors can stay open may differ only in delivery
 * policy that can be applied to an existing listener. Everything else
 * (socket type, path, mode, credentials, protocol options, [Unit] edges)
 * needs a fresh bind and therefore a restart. */
static bool policy_only_change(const nx_socket_unit *a, const nx_socket_unit *b)
{
    nx_socket_unit left = *a;
    nx_socket_unit right = *b;

    memset(left.description, 0, sizeof(left.description));
    memset(right.description, 0, sizeof(right.description));
    memset(left.service, 0, sizeof(left.service));
    memset(right.service, 0, sizeof(right.service));
    left.backlog = right.backlog = 0;
    left.accept = right.accept = false;
    left.layout = right.layout = NX_FD_LAYOUT_SYSTEMD;
    left.max_connections = right.max_connections = 0;
    left.max_connections_per_source = right.max_connections_per_source = 0;
    left.trigger_limit_interval_sec = right.trigger_limit_interval_sec = 0;
    left.trigger_limit_burst = right.trigger_limit_burst = 0;
    left.timeout_start_sec = right.timeout_start_sec = 0;
    left.timeout_stop_sec = right.timeout_stop_sec = 0;
    left.timeout_start_set = right.timeout_start_set = false;
    left.timeout_stop_set = right.timeout_stop_set = false;
    memset(left.fd_name, 0, sizeof(left.fd_name));
    memset(right.fd_name, 0, sizeof(right.fd_name));
    memset(left.log_dir, 0, sizeof(left.log_dir));
    memset(right.log_dir, 0, sizeof(right.log_dir));
    /* Endpoint identity is reconciled per listener above; only non-listener
     * unit options decide whether a retained descriptor is still valid. */
    left.endpoint_count = right.endpoint_count = 0;
    memset(left.endpoints, 0, sizeof(left.endpoints));
    memset(right.endpoints, 0, sizeof(right.endpoints));
    return memcmp(&left, &right, sizeof(left)) == 0;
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

static void restore_socket_flags(nx_socket_runtime *rt)
{
    int flags, target;

    if (rt->fd < 0) {
        return;
    }
    flags = fcntl(rt->fd, F_GETFL);
    if (flags < 0) {
        return;
    }
    target = flags;
    if (rt->accept && !rt->datagram &&
        (rt->kind == NX_SOCKET_KIND_STREAM || rt->kind == NX_SOCKET_KIND_SEQPACKET)) {
        target |= O_NONBLOCK;
    } else {
        target &= ~O_NONBLOCK;
        if (rt->original_flags_valid && (rt->original_flags & O_NONBLOCK) != 0) {
            target |= O_NONBLOCK;
        }
    }
    if (target != flags) {
        (void)fcntl(rt->fd, F_SETFL, target);
    }
}

static void restore_transfers(nx_activation *old, nx_activation *next, reload_state *state)
{
    size_t i;

    for (i = 0; i < next->socket_count; i++) {
        if (state->origin[i] < 0) {
            continue;
        }
        old->sockets[state->origin[i]] = state->old_runtime[state->origin[i]];
        restore_socket_flags(&old->sockets[state->origin[i]]);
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
    state->stale.unlink_hook = old->unlink_hook;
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
    bool retained[NX_SOCKET_UNIT_MAX][NX_SOCKET_ENDPOINT_MAX] = {{false}};
    bool copied[NX_SOCKET_UNIT_MAX][NX_SOCKET_ENDPOINT_MAX] = {{false}};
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
    /* Decide per endpoint, not per unit: a unit that adds or removes one
     * address can keep the untouched listener while binding the new one. */
    for (i = 0; i < next.unit_count; i++) {
        size_t old_index = find_unit(act, next.units[i].name);
        bool reused = false;

        if (old_index == NX_SOCKET_INDEX_NONE) {
            continue;
        }
        for (size_t j = 0; j < next.units[i].endpoint_count; j++) {
            size_t old_endpoint = find_endpoint(&act->units[old_index],
                                                &next.units[i].endpoints[j]);

            if (old_endpoint != NX_SOCKET_INDEX_NONE) {
                retained[i][j] = true;
                reused = true;
            }
        }
        if (reused && !policy_only_change(&act->units[old_index], &next.units[i])) {
            set_error(act, "socket reload rejected: a retained listener changed structural "
                            "options; restart required", diag);
            return NX_ERR_IO;
        }
    }
    /* New endpoints are bound before retained ones are copied. Start their
     * generation allocator above the live object so a retained and a new
     * endpoint of the same socket unit can never share a generation. */
    next.socket_generation = act->socket_generation;
    loop = act->event_loop;
    cb = act->event_cb;
    user = act->event_user;
    /* Retained endpoints keep their descriptors, so their nx-event sources
     * must be detached before the runtime structs are copied into `next`. */
    nx_activation_detach_event(act);
    err = nx_activation_prepare_selected(&next, &retained[0][0]);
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
        if (new_unit == NX_SOCKET_INDEX_NONE ||
            old_rt->endpoint_index >= act->units[old_unit].endpoint_count) {
            continue;
        }
        size_t new_endpoint = find_endpoint(&next.units[new_unit],
                                            &act->units[old_unit].endpoints[old_rt->endpoint_index]);
        if (new_endpoint == NX_SOCKET_INDEX_NONE ||
            !retained[new_unit][new_endpoint] || copied[new_unit][new_endpoint]) {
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
        state.old_runtime[i] = *old_rt;
        rt = &next.sockets[next.socket_count];
        *rt = *old_rt;
        rt->unit_index = new_unit;
        rt->endpoint_index = new_endpoint;
        rt->event_source = NULL;
        err = nx_socket_runtime_apply_policy(rt, &next.units[new_unit]);
        if (err != NX_OK) {
            set_error(act, "socket reload rejected: retained listener policy could not be "
                            "applied; old listeners kept", diag);
            restore_transfers(act, &next, &state);
            (void)nx_activation_close(&next);
            if (loop != NULL) {
                (void)nx_activation_attach_event(act, loop, cb, user);
            }
            return err;
        }
        if (next.socket_generation < rt->generation) {
            next.socket_generation = rt->generation;
        }
        state.origin[next.socket_count] = (ssize_t)i;
        copied[new_unit][new_endpoint] = true;
        transferred[i] = true;
        neutralise_runtime(old_rt);
        next.socket_count++;
    }
    if (loop != NULL) {
        err = nx_socket_attach_event(&next, loop, cb, user, act);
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
    if (err != NX_OK) {
        /* Removing old endpoints failed. Their path ownership now lives in
         * `stale`, but the old activation still carries the same records.
         * Keep the old configuration, mark cleanup pending, and discard the
         * new one instead of committing over the only remaining owner. */
        for (i = 0; i < act->socket_count; i++) {
            if (!transferred[i]) {
                act->sockets[i].fd = -1;
                act->sockets[i].state = NX_SOCKET_STATE_STOPPED;
            }
        }
        restore_transfers(act, &next, &state);
        (void)nx_activation_close(&next);
        act->cleanup_pending = true;
        if (loop != NULL) {
            (void)nx_activation_attach_event(act, loop, cb, user);
        }
        set_error(act, "socket reload rejected: old listener cleanup failed; "
                       "old listeners kept", diag);
        return NX_ERR_IO;
    }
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
