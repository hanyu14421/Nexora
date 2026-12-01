#define _POSIX_C_SOURCE 200809L

#include "dbus-control.h"

#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NX_DBUS_NAME "org.nexora.Manager1"
#define NX_DBUS_PATH "/org/nexora/Manager1"

static void usage(FILE *out, const char *argv0)
{
    (void)fprintf(out,
                  "usage: %s [--control=PATH] [--bus=system|session]\n"
                  "\n"
                  "Exposes org.nexora.Manager1 on D-Bus and forwards every request\n"
                  "to the NXIPC/1 control socket. It never loads units, opens\n"
                  "listeners or signals processes. The default bus is system; use\n"
                  "--bus=session for tests and per-user sessions.\n",
                  argv0);
}

int main(int argc, char **argv)
{
    DBusError err;
    DBusConnection *conn;
    const char *control = NULL;
    int bus = DBUS_BUS_SYSTEM;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(stdout, argv[0]);
            return 0;
        }
        if (strncmp(argv[i], "--control=", 10) == 0) {
            control = argv[i] + 10;
        } else if (strncmp(argv[i], "--bus=", 6) == 0) {
            if (strcmp(argv[i] + 6, "session") == 0) {
                bus = DBUS_BUS_SESSION;
            } else if (strcmp(argv[i] + 6, "system") == 0) {
                bus = DBUS_BUS_SYSTEM;
            } else {
                usage(stderr, argv[0]);
                return 2;
            }
        } else {
            usage(stderr, argv[0]);
            return 2;
        }
    }
    if (control == NULL) {
        (void)fprintf(stderr, "nx-dbus: --control=PATH is required\n");
        return 2;
    }
    dbus_error_init(&err);
    conn = dbus_bus_get_private((bus == DBUS_BUS_SESSION) ? DBUS_BUS_SESSION : DBUS_BUS_SYSTEM,
                                &err);
    if (conn == NULL) {
        (void)fprintf(stderr, "nx-dbus: cannot connect to bus: %s\n",
                      dbus_error_is_set(&err) ? err.message : "unknown error");
        dbus_error_free(&err);
        return 1;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    dbus_bus_request_name(conn, NX_DBUS_NAME, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (dbus_error_is_set(&err)) {
        (void)fprintf(stderr, "nx-dbus: cannot own %s: %s\n", NX_DBUS_NAME, err.message);
        dbus_error_free(&err);
        dbus_connection_close(conn);
        dbus_connection_unref(conn);
        return 1;
    }
    (void)fprintf(stderr, "nx-dbus: serving %s at %s (control %s)\n", NX_DBUS_NAME,
                  NX_DBUS_PATH, control);
    nx_dbus_serve(conn, control);
    dbus_connection_close(conn);
    dbus_connection_unref(conn);
    return 0;
}
