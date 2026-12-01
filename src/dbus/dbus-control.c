#define _POSIX_C_SOURCE 200809L

#include "dbus-control.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define DBUS_CONTROL_MAX 8192
#define DBUS_TIMEOUT_MS 3000

static int connect_control(const char *path)
{
    struct sockaddr_un un;
    int fd;

    if (path == NULL || strlen(path) >= sizeof(un.sun_path)) {
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&un, 0, sizeof(un));
    un.sun_family = AF_UNIX;
    (void)snprintf(un.sun_path, sizeof(un.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&un, sizeof(un)) != 0) {
        (void)close(fd);
        return -1;
    }
    return fd;
}

static bool wait_fd(int fd, short events)
{
    struct pollfd pfd = {.fd = fd, .events = events};

    for (;;) {
        int rc = poll(&pfd, 1, DBUS_TIMEOUT_MS);

        if (rc > 0) {
            return (pfd.revents & events) != 0;
        }
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
}

static bool read_line(int fd, char *line, size_t cap)
{
    size_t len = 0;

    while (len + 1u < cap) {
        char ch;

        if (!wait_fd(fd, POLLIN)) {
            return false;
        }
        if (read(fd, &ch, 1) != 1) {
            return false;
        }
        if (ch == '\n') {
            line[len] = '\0';
            return true;
        }
        line[len++] = ch;
    }
    return false;
}

static bool send_request(int fd, const char *request)
{
    char line[256];

    (void)snprintf(line, sizeof(line), "%s\n", request);
    if (!wait_fd(fd, POLLOUT)) {
        return false;
    }
    return write(fd, line, strlen(line)) == (ssize_t)strlen(line);
}

/* One request per connection: read the welcome, submit the command and
 * collect every response line up to END. This mirrors `nx ctl` framing. */
static int ipc_request(const char *control, const char *request, char *out, size_t cap,
                       char *err, size_t err_cap)
{
    int fd;
    char line[1024];
    size_t used = 0;

    fd = connect_control(control);
    if (fd < 0) {
        (void)snprintf(err, err_cap, "cannot connect to %s: %s", control, strerror(errno));
        return -1;
    }
    if (!read_line(fd, line, sizeof(line))) {
        (void)snprintf(err, err_cap, "no NXIPC/1 welcome from %s", control);
        (void)close(fd);
        return -1;
    }
    if (!send_request(fd, request)) {
        (void)snprintf(err, err_cap, "cannot send NXIPC/1 request");
        (void)close(fd);
        return -1;
    }
    out[0] = '\0';
    bool multi = strcmp(request, "list") == 0 || strncmp(request, "subscribe", 9) == 0;
    for (;;) {
        size_t len;

        if (!read_line(fd, line, sizeof(line))) {
            (void)snprintf(err, err_cap, "timeout waiting for NXIPC/1 response");
            (void)close(fd);
            return -1;
        }
        if (used + strlen(line) + 2u >= cap) {
            (void)snprintf(err, err_cap, "NXIPC/1 response exceeds %u bytes", (unsigned)cap);
            (void)close(fd);
            return -1;
        }
        len = strlen(line);
        memcpy(out + used, line, len);
        used += len;
        out[used++] = '\n';
        out[used] = '\0';
        if (strncmp(line, "END ", 4) == 0) {
            break;
        }
        if (strncmp(line, "ERR ", 4) == 0) {
            break;
        }
        if (!multi) {
            break;
        }
    }
    (void)close(fd);
    return 0;
}

static void append_string(DBusMessageIter *it, const char *text)
{
    (void)dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &text);
}

static void reply_string(DBusConnection *conn, DBusMessage *msg, const char *text)
{
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter it;

    if (reply == NULL) {
        return;
    }
    dbus_message_iter_init_append(reply, &it);
    append_string(&it, text);
    (void)dbus_connection_send(conn, reply, NULL);
    dbus_message_unref(reply);
}

static void reply_lines(DBusConnection *conn, DBusMessage *msg, const char *text)
{
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter it;
    DBusMessageIter array;
    char *copy;
    char *save = NULL;
    char *line;

    if (reply == NULL) {
        return;
    }
    dbus_message_iter_init_append(reply, &it);
    (void)dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &array);
    copy = strdup(text);
    if (copy != NULL) {
        for (line = strtok_r(copy, "\n", &save); line != NULL;
             line = strtok_r(NULL, "\n", &save)) {
            append_string(&array, line);
        }
    }
    (void)dbus_message_iter_close_container(&it, &array);
    (void)dbus_connection_send(conn, reply, NULL);
    dbus_message_unref(reply);
    free(copy);
}

static void reply_error(DBusConnection *conn, DBusMessage *msg, const char *name, const char *text)
{
    DBusMessage *reply = dbus_message_new_error(msg, name, text);

    if (reply != NULL) {
        (void)dbus_connection_send(conn, reply, NULL);
        dbus_message_unref(reply);
    }
}

static const char *string_arg(DBusMessage *msg, char *buf, size_t cap)
{
    const char *unit = NULL;

    if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &unit, DBUS_TYPE_INVALID) ||
        unit == NULL || unit[0] == '\0') {
        return NULL;
    }
    (void)snprintf(buf, cap, "%s", unit);
    return buf;
}

static int dispatch(DBusConnection *conn, DBusMessage *msg, const char *control)
{
    const char *member = dbus_message_get_member(msg);
    char request[160];
    char unit[128];
    char out[DBUS_CONTROL_MAX];
    char err[160];

    if (member == NULL) {
        return 0;
    }
    if (strcmp(member, "Ping") == 0) {
        if (ipc_request(control, "ping", out, sizeof(out), err, sizeof(err)) != 0) {
            reply_error(conn, msg, DBUS_ERROR_FAILED, err);
            return 1;
        }
        reply_string(conn, msg, out);
        return 1;
    }
    if (strcmp(member, "ListUnits") == 0) {
        if (ipc_request(control, "list", out, sizeof(out), err, sizeof(err)) != 0) {
            reply_error(conn, msg, DBUS_ERROR_FAILED, err);
            return 1;
        }
        reply_lines(conn, msg, out);
        return 1;
    }
    if (strcmp(member, "GetUnitStatus") == 0) {
        if (string_arg(msg, unit, sizeof(unit)) == NULL) {
            reply_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "unit name required");
            return 1;
        }
        (void)snprintf(request, sizeof(request), "status %s", unit);
    } else if (strcmp(member, "StartUnit") == 0 || strcmp(member, "StopUnit") == 0 ||
               strcmp(member, "ReloadUnit") == 0 || strcmp(member, "RestartUnit") == 0) {
        const char *verb = member[0] == 'S' && member[1] == 't' ? "start" : "reload";

        if (strcmp(member, "StopUnit") == 0) {
            verb = "stop";
        } else if (strcmp(member, "RestartUnit") == 0) {
            verb = "restart";
        }
        if (string_arg(msg, unit, sizeof(unit)) == NULL) {
            reply_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "unit name required");
            return 1;
        }
        (void)snprintf(request, sizeof(request), "%s %s", verb, unit);
    } else {
        return 0;
    }
    if (ipc_request(control, request, out, sizeof(out), err, sizeof(err)) != 0) {
        reply_error(conn, msg, DBUS_ERROR_FAILED, err);
    } else {
        reply_string(conn, msg, out);
    }
    return 1;
}

static const char introspection_xml[] =
    "<node>"
    "<interface name='org.nexora.Manager1'>"
    "<method name='Ping'><arg direction='out' type='s'/></method>"
    "<method name='ListUnits'><arg direction='out' type='as'/></method>"
    "<method name='GetUnitStatus'><arg direction='in' type='s'/>"
    "<arg direction='out' type='s'/></method>"
    "<method name='StartUnit'><arg direction='in' type='s'/>"
    "<arg direction='out' type='s'/></method>"
    "<method name='StopUnit'><arg direction='in' type='s'/>"
    "<arg direction='out' type='s'/></method>"
    "<method name='RestartUnit'><arg direction='in' type='s'/>"
    "<arg direction='out' type='s'/></method>"
    "<method name='ReloadUnit'><arg direction='in' type='s'/>"
    "<arg direction='out' type='s'/></method>"
    "</interface>"
    "<interface name='org.freedesktop.DBus.Introspectable'>"
    "<method name='Introspect'><arg direction='out' type='s'/></method>"
    "</interface>"
    "</node>";

void nx_dbus_serve(DBusConnection *conn, const char *control_path)
{
    while (dbus_connection_read_write_dispatch(conn, 200)) {
        DBusMessage *msg;

        while ((msg = dbus_connection_pop_message(conn)) != NULL) {
            DBusMessage *reply;
            int handled = 0;

            if (dbus_message_is_method_call(msg, "org.freedesktop.DBus.Introspectable",
                                            "Introspect")) {
                reply = dbus_message_new_method_return(msg);
                if (reply != NULL) {
                    DBusMessageIter it;

                    dbus_message_iter_init_append(reply, &it);
                    append_string(&it, introspection_xml);
                    (void)dbus_connection_send(conn, reply, NULL);
                    dbus_message_unref(reply);
                }
                handled = 1;
            } else if (dbus_message_get_interface(msg) != NULL &&
                       strcmp(dbus_message_get_interface(msg), "org.nexora.Manager1") == 0 &&
                       dbus_message_get_member(msg) != NULL) {
                handled = dispatch(conn, msg, control_path);
            }
            if (!handled && dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_CALL) {
                reply_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD,
                            "unknown Nexora control method");
            }
            dbus_message_unref(msg);
        }
        (void)dbus_connection_flush(conn);
    }
}
