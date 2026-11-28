#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"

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
            /* Only the path this manager successfully bound is removed. Keep
             * the ownership record if unlink fails so a later close can retry. */
            int rc = act->unlink_hook != NULL ? act->unlink_hook(act->sockets[i].unix_path)
                                              : unlink(act->sockets[i].unix_path);
            if (rc != 0 && errno != ENOENT) {
                failed = true;
            } else {
                act->sockets[i].owns_path = false;
                act->sockets[i].unix_path[0] = '\0';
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

