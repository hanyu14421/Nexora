#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "nexora/activation/fdholder.h"
#include "socket-internal.h"

#include <stdio.h>
#include <unistd.h>

static nx_error import_runtime(nx_activation *act, const nx_socket_unit *unit,
                               nx_socket_source source, int fd)
{
    nx_socket_runtime *rt;
    nx_error err;

    if (act == NULL || unit == NULL || fd < 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    rt = nx_socket_reserve(act, unit, NX_SOCKET_INDEX_NONE, NX_SOCKET_INDEX_NONE);
    if (rt == NULL) {
        return NX_ERR_PARSE;
    }
    err = nx_socket_attach(act, unit, source, fd, false, NULL, rt);
    if (err != NX_OK) {
        return err;
    }
    act->socket_count++;
    return NX_OK;
}

nx_error nx_activation_import_fd(nx_activation *act, const nx_socket_unit *unit, int fd)
{
    nx_error err;
    if (act == NULL || unit == NULL || fd < 0) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (act->prepared) {
        (void)snprintf(act->last_error, sizeof(act->last_error),
                       "cannot import a listener after prepare");
        return NX_ERR_CONFLICT;
    }
    err = import_runtime(act, unit, NX_SOCKET_SOURCE_IMPORTED, fd);
    if (err != NX_OK) {
        close(fd);
    }
    return err;
}

nx_error nx_activation_import_from_fdholder(nx_activation *act, const nx_socket_unit *unit,
                                            const char *holder_path, const char *id)
{
    int fd = -1;
    nx_error err;

    if (act == NULL || unit == NULL || holder_path == NULL || id == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (act->prepared) {
        (void)snprintf(act->last_error, sizeof(act->last_error),
                       "cannot retrieve a fdholder listener after prepare");
        return NX_ERR_CONFLICT;
    }
    err = nx_fdholder_retrieve(holder_path, id, false, &fd);
    if (err != NX_OK) {
        (void)snprintf(act->last_error, sizeof(act->last_error),
                       "cannot retrieve '%s' from fdholder '%s'", id, holder_path);
        return err;
    }
    err = import_runtime(act, unit, NX_SOCKET_SOURCE_FDHOLDER, fd);
    if (err != NX_OK) {
        close(fd);
    }
    return err;
}
