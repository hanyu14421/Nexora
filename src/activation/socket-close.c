#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

nx_error nx_activation_close(nx_activation *act)
{
    size_t i;
    bool failed = false;

    if (act == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_activation_detach_event(act);
    for (i = 0; i < act->socket_count; i++) {
        nx_socket_runtime *rt = &act->sockets[i];
        bool endpoint_failed = false;

        rt->state = NX_SOCKET_STATE_STOPPING;
        if (rt->fd >= 0) {
            if (close(rt->fd) != 0) {
                if (errno != EBADF) {
                    char message[400];
                    (void)snprintf(message, sizeof(message), "close failed for '%s': %s", rt->name,
                                   strerror(errno));
                    nx_socket_fail(act, rt, message);
                    endpoint_failed = true;
                    failed = true;
                }
            }
            rt->fd = -1;
        }
        if (rt->unix_path[0] != '\0' && rt->unit_index < act->unit_count) {
            nx_socket_symlinks_remove(&act->units[rt->unit_index], rt->unix_path, rt);
        }
        if (rt->owns_path && rt->unix_path[0] != '\0') {
            /* Only the path this manager successfully bound is removed. Keep
             * the ownership record if unlink fails so a later close can retry. */
            if (rt->path_identity_valid && !nx_socket_path_is_owned(rt->unix_path, rt)) {
                /* The pathname no longer names our socket node: somebody
                 * replaced it, so never unlink the replacement. */
                rt->owns_path = false;
                rt->path_identity_valid = false;
                rt->unix_path[0] = '\0';
            } else {
                int rc = act->unlink_hook != NULL ? act->unlink_hook(rt->unix_path)
                                                  : unlink(rt->unix_path);
                if (rc != 0 && errno != ENOENT) {
                    char message[400];
                    (void)snprintf(message, sizeof(message), "unlink failed for '%s': %s",
                                   rt->unix_path, strerror(errno));
                    nx_socket_fail(act, rt, message);
                    endpoint_failed = true;
                    failed = true;
                } else {
                    rt->owns_path = false;
                    rt->path_identity_valid = false;
                    rt->unix_path[0] = '\0';
                }
            }
        }
        if (!endpoint_failed) {
            rt->state = NX_SOCKET_STATE_STOPPED;
        }
    }
    act->prepared = false;
    if (failed) {
        act->cleanup_pending = true;
        return NX_ERR_IO;
    }
    act->cleanup_pending = false;
    act->socket_count = 0;
    act->poll_cursor = 0;
    return NX_OK;
}

