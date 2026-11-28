#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <errno.h>
#include <stdio.h>
#include <unistd.h>

static void set_error(nx_activation *act, const char *message)
{
    if (act != NULL) {
        (void)snprintf(act->last_error, sizeof(act->last_error), "%s", message);
    }
}

nx_error nx_activation_close(nx_activation *act)
{
    size_t i;
    bool failed = false;

    if (act == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < act->socket_count; i++) {
        if (act->sockets[i].fd >= 0) {
            if (close(act->sockets[i].fd) != 0) failed = true;
            act->sockets[i].fd = -1;
        }
        if (act->sockets[i].owns_path && act->sockets[i].unix_path[0] != '\0') {
            nx_socket_runtime *rt = &act->sockets[i];
            /* Only the path this manager successfully bound is removed. Keep
             * the ownership record if unlink fails so a later close can retry. */
            if (rt->path_identity_valid &&
                !nx_socket_path_is_owned(rt->unix_path, rt)) {
                /* The pathname no longer names our socket node: somebody
                 * replaced it, so never unlink the replacement. */
                rt->owns_path = false;
                rt->path_identity_valid = false;
                rt->unix_path[0] = '\0';
                continue;
            }
            {
                int rc = act->unlink_hook != NULL ? act->unlink_hook(rt->unix_path)
                                                  : unlink(rt->unix_path);
                if (rc != 0 && errno != ENOENT) {
                    failed = true;
                } else {
                    rt->owns_path = false;
                    rt->path_identity_valid = false;
                    rt->unix_path[0] = '\0';
                }
            }
        }
    }
    act->prepared = false;
    if (failed) {
        act->cleanup_pending = true;
        set_error(act, "failed to close one or more activation resources");
        return NX_ERR_IO;
    }
    act->cleanup_pending = false;
    act->socket_count = 0;
    return NX_OK;
}

