#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"

#include <stdio.h>
#include <string.h>

#include "socket-config-internal.h"

nx_error nx_socket_config_add_exec(nx_socket_unit *unit, nx_socket_exec_phase phase,
                                   const char *value, int line, nx_unit_diag *diag)
{
    unsigned index = (unsigned)phase;

    if (index >= 4 || value[0] == '\0') {
        if (diag != NULL) {
            diag->line = line;
            (void)snprintf(diag->message, sizeof(diag->message), "empty Exec command");
        }
        return NX_ERR_PARSE;
    }
    if (unit->exec_command_count[index] >= NX_SOCKET_EXEC_MAX) {
        if (diag != NULL) {
            diag->line = line;
            (void)snprintf(diag->message, sizeof(diag->message),
                           "too many Exec commands (limit %d)", NX_SOCKET_EXEC_MAX);
        }
        return NX_ERR_PARSE;
    }
    if (strlen(value) >= NX_SOCKET_EXEC_CMD_MAX) {
        if (diag != NULL) {
            diag->line = line;
            (void)snprintf(diag->message, sizeof(diag->message), "Exec command too long");
        }
        return NX_ERR_PARSE;
    }
    (void)snprintf(unit->exec_commands[index][unit->exec_command_count[index]],
                   NX_SOCKET_EXEC_CMD_MAX, "%s", value);
    unit->exec_command_count[index]++;
    return NX_OK;
}
