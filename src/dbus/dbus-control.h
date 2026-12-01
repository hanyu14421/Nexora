#ifndef NEXORA_DBUS_CONTROL_H
#define NEXORA_DBUS_CONTROL_H

#include <dbus/dbus.h>

/* Serve org.nexora.Manager1 on one bus connection. All lifecycle requests
 * are forwarded verbatim to the NXIPC/1 control socket; this process never
 * loads units or signals processes itself. */
void nx_dbus_serve(DBusConnection *conn, const char *control_path);

#endif
