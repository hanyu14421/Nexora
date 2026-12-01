#define _POSIX_C_SOURCE 200809L

#include "dbus-control.h"
#include "dbus-ipc.h"
#include "dbus-model.h"
#include "dbus-introspect.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define NX_MANAGER_PATH "/org/nexora/Manager1"
#define NX_MANAGER_IFACE "org.nexora.Manager1"
#define NX_UNIT_IFACE "org.nexora.Unit1"
#define NX_PROPERTIES_IFACE "org.freedesktop.DBus.Properties"
#define NX_UNIT_PREFIX "/org/nexora/units/"
#define NX_UNIT_PREFIX_LEN 18u

typedef struct {
    char name[32];
    char type;
    char text[192];
} nx_prop;

static void append_string(DBusMessageIter *it, const char *text)
{
    (void)dbus_message_iter_append_basic(it, DBUS_TYPE_STRING, &text);
}

static void append_object_path(DBusMessageIter *it, const char *path)
{
    (void)dbus_message_iter_append_basic(it, DBUS_TYPE_OBJECT_PATH, &path);
}

static void send_message(DBusConnection *conn, DBusMessage *msg)
{
    if (msg != NULL) {
        (void)dbus_connection_send(conn, msg, NULL);
        dbus_message_unref(msg);
    }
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
    send_message(conn, reply);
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
    send_message(conn, reply);
    free(copy);
}

static void reply_error(DBusConnection *conn, DBusMessage *msg, const char *name, const char *text)
{
    send_message(conn, dbus_message_new_error(msg, name, text));
}

static const char *string_arg(DBusMessage *msg, char *buf, size_t cap)
{
    const char *value = NULL;

    if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &value, DBUS_TYPE_INVALID) ||
        value == NULL || value[0] == '\0') {
        return NULL;
    }
    (void)snprintf(buf, cap, "%s", value);
    return buf;
}

static bool parse_bool(const char *s)
{
    return s != NULL && (strcmp(s, "1") == 0 || strcmp(s, "yes") == 0 ||
                         strcmp(s, "true") == 0);
}

static void prop_add(nx_prop *props, size_t *count, size_t cap, const char *name, char type,
                     const char *text)
{
    if (*count >= cap) {
        return;
    }
    (void)snprintf(props[*count].name, sizeof(props[*count].name), "%s", name);
    props[*count].type = type;
    (void)snprintf(props[*count].text, sizeof(props[*count].text), "%s",
                   text == NULL ? "" : text);
    (*count)++;
}

static void prop_field(nx_prop *props, size_t *count, size_t cap, const char *name, char type,
                       const char *line, const char *key, const char *fallback)
{
    char value[160];

    if (nx_dbus_field(line, key, value, sizeof(value))) {
        prop_add(props, count, cap, name, type, value);
    } else {
        prop_add(props, count, cap, name, type, fallback);
    }
}

static size_t collect_props(const nx_dbus_unit *unit, const char *status, nx_prop *props, size_t cap)
{
    size_t count = 0;

    prop_add(props, &count, cap, "Name", 's', unit->name);
    prop_add(props, &count, cap, "Kind", 's', unit->kind);
    prop_field(props, &count, cap, "State", 's', status, "state", unit->state);
    prop_add(props, &count, cap, "Service", 's', unit->service);
    if (strcmp(unit->kind, "service") == 0) {
        prop_field(props, &count, cap, "Phase", 's', status, "phase", "unknown");
        prop_field(props, &count, cap, "Explicit", 'b', status, "explicit", "0");
        prop_field(props, &count, cap, "Busy", 'b', status, "busy", "0");
        prop_field(props, &count, cap, "Pid", 'i', status, "pid", "0");
        prop_field(props, &count, cap, "Reason", 's', status, "reason", "");
    } else if (strcmp(unit->kind, "socket") == 0) {
        prop_field(props, &count, cap, "Accept", 'b', status, "accept", "0");
        prop_field(props, &count, cap, "Armed", 'b', status, "armed", "0");
        prop_field(props, &count, cap, "Fd", 'i', status, "fd", "-1");
        prop_field(props, &count, cap, "Port", 'u', status, "port", "0");
        prop_field(props, &count, cap, "UnixPath", 's', status, "unix", "");
        prop_field(props, &count, cap, "LastError", 's', status, "last_error", "");
    } else {
        prop_field(props, &count, cap, "Persistent", 'b', status, "persistent", "0");
        prop_field(props, &count, cap, "Triggers", 't', status, "triggers", "0");
    }
    return count;
}

static void append_variant(DBusMessageIter *it, const nx_prop *prop)
{
    DBusMessageIter var;

    (void)dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, (char[]){prop->type, '\0'},
                                           &var);
    if (prop->type == 's') {
        append_string(&var, prop->text);
    } else if (prop->type == 'b') {
        dbus_bool_t b = parse_bool(prop->text);
        (void)dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &b);
    } else if (prop->type == 'i') {
        dbus_int32_t i = (dbus_int32_t)strtol(prop->text, NULL, 10);
        (void)dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &i);
    } else if (prop->type == 'u') {
        dbus_uint32_t u = (dbus_uint32_t)strtoul(prop->text, NULL, 10);
        (void)dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &u);
    } else {
        dbus_uint64_t t = (dbus_uint64_t)strtoull(prop->text, NULL, 10);
        (void)dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT64, &t);
    }
    (void)dbus_message_iter_close_container(it, &var);
}

static void append_prop_dict(DBusMessageIter *it, const nx_prop *props, size_t count)
{
    DBusMessageIter dict;

    (void)dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    for (size_t i = 0; i < count; i++) {
        DBusMessageIter entry;
        const char *name = props[i].name;

        (void)dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
        append_string(&entry, name);
        append_variant(&entry, &props[i]);
        (void)dbus_message_iter_close_container(&dict, &entry);
    }
    (void)dbus_message_iter_close_container(it, &dict);
}

static void manager_props(nx_prop *props, size_t *count, size_t cap, uint32_t units)
{
    char number[32];

    (void)snprintf(number, sizeof(number), "%u", units);
    prop_add(props, count, cap, "Version", 's', "0.1.3");
    prop_add(props, count, cap, "UnitCount", 'u', number);
}

static void reply_properties_get(DBusConnection *conn, DBusMessage *msg, const nx_prop *props,
                                 size_t count)
{
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter it;
    const char *iface = NULL;
    const char *name = NULL;

    if (reply == NULL) {
        return;
    }
    if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface, DBUS_TYPE_STRING, &name,
                               DBUS_TYPE_INVALID)) {
        reply_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "interface and property required");
        dbus_message_unref(reply);
        return;
    }
    for (size_t i = 0; i < count; i++) {
        if (strcmp(props[i].name, name) == 0) {
            dbus_message_iter_init_append(reply, &it);
            append_variant(&it, &props[i]);
            send_message(conn, reply);
            return;
        }
    }
    reply_error(conn, msg, DBUS_ERROR_UNKNOWN_PROPERTY, name);
    dbus_message_unref(reply);
}

static void reply_properties_get_all(DBusConnection *conn, DBusMessage *msg, const nx_prop *props,
                                     size_t count)
{
    DBusMessage *reply = dbus_message_new_method_return(msg);
    DBusMessageIter it;

    if (reply == NULL) {
        return;
    }
    dbus_message_iter_init_append(reply, &it);
    append_prop_dict(&it, props, count);
    send_message(conn, reply);
}

static void reply_properties_set(DBusConnection *conn, DBusMessage *msg)
{
    reply_error(conn, msg, DBUS_ERROR_PROPERTY_READ_ONLY, "Nexora unit properties are read-only");
}

static int ipc_error(DBusConnection *conn, DBusMessage *msg, const char *control, const char *verb,
                     const char *unit)
{
    char request[192];
    char out[8192];
    char err[160];

    (void)snprintf(request, sizeof(request), "%s %s", verb, unit);
    if (nx_dbus_ipc_request(control, request, out, sizeof(out), err, sizeof(err)) != 0) {
        reply_error(conn, msg, DBUS_ERROR_FAILED, err);
        return 1;
    }
    reply_string(conn, msg, out);
    return 1;
}

static void reply_introspect(DBusConnection *conn, DBusMessage *msg, const char *xml)
{
    reply_string(conn, msg, xml);
}

static int dispatch_manager(DBusConnection *conn, DBusMessage *msg, const char *control,
                            nx_dbus_registry *reg)
{
    const char *member = dbus_message_get_member(msg);
    const char *iface = dbus_message_get_interface(msg);
    char unit[160];
    char path[300];
    char out[8192];
    char err[160];

    if (iface != NULL && strcmp(iface, NX_PROPERTIES_IFACE) == 0) {
        nx_prop props[4];

        nx_dbus_registry_refresh(reg, control);
        size_t count = 0;

        manager_props(props, &count, 4, (uint32_t)reg->count);
        if (strcmp(member, "Get") == 0) {
            reply_properties_get(conn, msg, props, count);
        } else if (strcmp(member, "GetAll") == 0) {
            reply_properties_get_all(conn, msg, props, count);
        } else if (strcmp(member, "Set") == 0) {
            reply_properties_set(conn, msg);
        } else {
            return 0;
        }
        return 1;
    }
    if (iface == NULL || strcmp(iface, NX_MANAGER_IFACE) != 0) {
        return 0;
    }
    if (strcmp(member, "Ping") == 0) {
        if (nx_dbus_ipc_request(control, "ping", out, sizeof(out), err, sizeof(err)) != 0) {
            reply_error(conn, msg, DBUS_ERROR_FAILED, err);
        } else {
            reply_string(conn, msg, out);
        }
        return 1;
    }
    if (strcmp(member, "ListUnits") == 0) {
        DBusMessage *reply = dbus_message_new_method_return(msg);
        DBusMessageIter it;
        DBusMessageIter array;

        if (reply == NULL) {
            return 1;
        }
        nx_dbus_registry_refresh(reg, control);
        dbus_message_iter_init_append(reply, &it);
        (void)dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(sssso)", &array);
        for (size_t i = 0; i < reg->count; i++) {
            DBusMessageIter entry;
            const nx_dbus_unit *u = &reg->units[i];

            (void)dbus_message_iter_open_container(&array, DBUS_TYPE_STRUCT, NULL, &entry);
            append_string(&entry, u->name);
            append_string(&entry, u->kind);
            append_string(&entry, u->state);
            append_string(&entry, u->service);
            append_object_path(&entry, u->path);
            (void)dbus_message_iter_close_container(&array, &entry);
        }
        (void)dbus_message_iter_close_container(&it, &array);
        send_message(conn, reply);
        return 1;
    }
    if (strcmp(member, "GetUnit") == 0) {
        const nx_dbus_unit *u;
        DBusMessage *reply;

        nx_dbus_registry_refresh(reg, control);
        if (string_arg(msg, unit, sizeof(unit)) == NULL) {
            reply_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "unit name required");
            return 1;
        }
        u = nx_dbus_registry_by_name(reg, unit);
        if (u == NULL) {
            reply_error(conn, msg, DBUS_ERROR_UNKNOWN_OBJECT, unit);
            return 1;
        }
        reply = dbus_message_new_method_return(msg);
        if (reply != NULL) {
            DBusMessageIter it;

            dbus_message_iter_init_append(reply, &it);
            append_object_path(&it, u->path);
            send_message(conn, reply);
        }
        return 1;
    }
    if (strcmp(member, "GetUnitStatus") == 0) {
        const nx_dbus_unit *u;

        nx_dbus_registry_refresh(reg, control);
        if (string_arg(msg, unit, sizeof(unit)) == NULL) {
            reply_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "unit name required");
            return 1;
        }
        u = nx_dbus_registry_by_name(reg, unit);
        if (u == NULL) {
            reply_error(conn, msg, DBUS_ERROR_UNKNOWN_OBJECT, unit);
            return 1;
        }
        return ipc_error(conn, msg, control, "status", u->name);
    }
    if (strcmp(member, "StartUnit") == 0 || strcmp(member, "StopUnit") == 0 ||
        strcmp(member, "RestartUnit") == 0 || strcmp(member, "ReloadUnit") == 0) {
        const char *verb = member[0] == 'S' && member[1] == 't' ? "start" : "reload";
        const nx_dbus_unit *u;

        if (strcmp(member, "StopUnit") == 0) {
            verb = "stop";
        } else if (strcmp(member, "RestartUnit") == 0) {
            verb = "restart";
        }
        nx_dbus_registry_refresh(reg, control);
        if (string_arg(msg, unit, sizeof(unit)) == NULL) {
            reply_error(conn, msg, DBUS_ERROR_INVALID_ARGS, "unit name required");
            return 1;
        }
        u = nx_dbus_registry_by_name(reg, unit);
        if (u == NULL) {
            reply_error(conn, msg, DBUS_ERROR_UNKNOWN_OBJECT, unit);
            return 1;
        }
        return ipc_error(conn, msg, control, verb, u->name);
    }
    (void)path;
    return 0;
}

static int dispatch_unit(DBusConnection *conn, DBusMessage *msg, const char *control,
                         nx_dbus_registry *reg, const char *path)
{
    const nx_dbus_unit *unit;
    const char *iface = dbus_message_get_interface(msg);
    const char *member = dbus_message_get_member(msg);
    char status[8192];
    nx_prop props[20];
    size_t count;

    unit = nx_dbus_registry_by_path(reg, path);
    if (unit == NULL) {
        reply_error(conn, msg, DBUS_ERROR_UNKNOWN_OBJECT, path);
        return 1;
    }
    if (iface != NULL && strcmp(iface, NX_PROPERTIES_IFACE) == 0) {
        if (nx_dbus_status(control, unit, status, sizeof(status)) != 0) {
            (void)snprintf(status, sizeof(status), "ERR unavailable");
        }
        count = collect_props(unit, status, props, 20);
        if (strcmp(member, "Get") == 0) {
            reply_properties_get(conn, msg, props, count);
        } else if (strcmp(member, "GetAll") == 0) {
            reply_properties_get_all(conn, msg, props, count);
        } else if (strcmp(member, "Set") == 0) {
            reply_properties_set(conn, msg);
        } else {
            return 0;
        }
        return 1;
    }
    if (iface == NULL || strcmp(iface, NX_UNIT_IFACE) != 0) {
        return 0;
    }
    if (strcmp(member, "Start") == 0 || strcmp(member, "Stop") == 0 ||
        strcmp(member, "Restart") == 0 || strcmp(member, "Reload") == 0) {
        const char *verb = "start";

        if (strcmp(member, "Stop") == 0) {
            verb = "stop";
        } else if (strcmp(member, "Restart") == 0) {
            verb = "restart";
        } else if (strcmp(member, "Reload") == 0) {
            verb = "reload";
        }
        return ipc_error(conn, msg, control, verb, unit->name);
    }
    return 0;
}

static void emit_state_signal(DBusConnection *conn, const char *line)
{
    char unit[160];
    char state[64];
    char reason[256];
    char path[300];
    DBusMessage *signal;

    if (!nx_dbus_field(line, "unit", unit, sizeof(unit)) ||
        !nx_dbus_field(line, "new", state, sizeof(state))) {
        return;
    }
    if (!nx_dbus_field(line, "msg", reason, sizeof(reason))) {
        reason[0] = '\0';
    }
    if (strstr(unit, ".service") == NULL && strstr(unit, ".socket") == NULL &&
        strstr(unit, ".timer") == NULL) {
        char full[168];

        if (strlen(unit) + 8u < sizeof(full)) {
            (void)snprintf(full, sizeof(full), "%s.service", unit);
            (void)nx_dbus_unit_path(full, path, sizeof(path));
        }
    } else {
        (void)nx_dbus_unit_path(unit, path, sizeof(path));
    }
    signal = dbus_message_new_signal(NX_MANAGER_PATH, NX_MANAGER_IFACE, "UnitStateChanged");
    if (signal == NULL) {
        return;
    }
    DBusMessageIter it;

    dbus_message_iter_init_append(signal, &it);
    append_object_path(&it, path);
    append_string(&it, state);
    append_string(&it, reason);
    send_message(conn, signal);
}

static void drain_events(DBusConnection *conn, int *fd, char *buf, size_t *len, size_t cap)
{
    if (*fd < 0) {
        return;
    }
    for (;;) {
        ssize_t n = recv(*fd, buf + *len, cap - *len, MSG_DONTWAIT);

        if (n > 0) {
            *len += (size_t)n;
            if (*len == cap) {
                *len = 0;
            }
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        }
        if (n <= 0) {
            (void)close(*fd);
            *fd = -1;
            return;
        }
    }
    size_t start = 0;
    for (size_t i = 0; i < *len; i++) {
        if (buf[i] == '\n') {
            char line[1024];
            size_t linelen = i - start;

            if (linelen >= sizeof(line)) {
                linelen = sizeof(line) - 1u;
            }
            memcpy(line, buf + start, linelen);
            line[linelen] = '\0';
            if (strncmp(line, "EVENT ", 6) == 0) {
                emit_state_signal(conn, line);
            }
            start = i + 1u;
        }
    }
    if (start > 0) {
        memmove(buf, buf + start, *len - start);
        *len -= start;
    }
}

void nx_dbus_serve(DBusConnection *conn, const char *control_path)
{
    nx_dbus_registry reg;
    char event_buf[4096];
    size_t event_len = 0;
    char err[160];
    int sub_fd;

    memset(&reg, 0, sizeof(reg));
    sub_fd = nx_dbus_ipc_subscribe(control_path, err, sizeof(err));
    if (sub_fd < 0) {
        (void)fprintf(stderr, "nx-dbus: signals disabled: %s\n", err);
    }
    while (dbus_connection_read_write_dispatch(conn, 50)) {
        DBusMessage *msg;

        drain_events(conn, &sub_fd, event_buf, &event_len, sizeof(event_buf));
        while ((msg = dbus_connection_pop_message(conn)) != NULL) {
            int handled = 0;
            const char *path = dbus_message_get_path(msg);
            const char *iface = dbus_message_get_interface(msg);
            const char *member = dbus_message_get_member(msg);

            if (path == NULL) {
                path = "";
            }
            if (dbus_message_is_method_call(msg, "org.freedesktop.DBus.Introspectable",
                                            "Introspect")) {
                reply_introspect(conn, msg,
                                 strncmp(path, NX_UNIT_PREFIX, NX_UNIT_PREFIX_LEN) == 0 ? NX_DBUS_UNIT_XML :
                                 NX_DBUS_MANAGER_XML);
                handled = 1;
            } else if (strcmp(path, NX_MANAGER_PATH) == 0) {
                handled = dispatch_manager(conn, msg, control_path, &reg);
            } else if (strncmp(path, NX_UNIT_PREFIX, NX_UNIT_PREFIX_LEN) == 0) {
                nx_dbus_registry_refresh(&reg, control_path);
                handled = dispatch_unit(conn, msg, control_path, &reg, path);
            }
            if (!handled && iface != NULL && member != NULL &&
                dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_CALL) {
                reply_error(conn, msg, DBUS_ERROR_UNKNOWN_METHOD, member);
            }
            dbus_message_unref(msg);
        }
        (void)dbus_connection_flush(conn);
    }
    if (sub_fd >= 0) {
        (void)close(sub_fd);
    }
}
