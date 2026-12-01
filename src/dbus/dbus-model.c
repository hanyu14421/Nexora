#define _POSIX_C_SOURCE 200809L

#include "dbus-model.h"
#include "dbus-ipc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool suffix(const char *name, const char *tail)
{
    size_t len = strlen(name);
    size_t tlen = strlen(tail);

    return len > tlen && strcmp(name + len - tlen, tail) == 0;
}

static void base_name(const char *name, char *out, size_t cap)
{
    (void)snprintf(out, cap, "%s", name);
    if (suffix(out, ".service")) {
        out[strlen(out) - 8u] = '\0';
    } else if (suffix(out, ".socket") || suffix(out, ".timer")) {
        out[strlen(out) - 7u] = '\0';
    }
}

const char *nx_dbus_unit_path(const char *name, char *out, size_t cap)
{
    static const char prefix[] = "/org/nexora/units/u";
    size_t used = sizeof(prefix) - 1u;

    if (name == NULL || name[0] == '\0' || used + strlen(name) * 2u + 1u >= cap) {
        return NULL;
    }
    memcpy(out, prefix, used);
    for (size_t i = 0; name[i] != '\0'; i++) {
        static const char hex[] = "0123456789abcdef";

        out[used++] = hex[((unsigned char)name[i]) >> 4u];
        out[used++] = hex[((unsigned char)name[i]) & 0x0fu];
    }
    out[used] = '\0';
    return out;
}

bool nx_dbus_field(const char *line, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key);

    if (line == NULL || key == NULL || klen == 0 || cap == 0) {
        return false;
    }
    for (const char *p = line; (p = strstr(p, key)) != NULL; p += klen) {
        if (p != line && p[-1] != ' ' && p[-1] != '\t') {
            continue;
        }
        if (p[klen] != '=') {
            continue;
        }
        p += klen + 1u;
        if (*p == '"') {
            p++;
            size_t used = 0;
            while (*p != '\0' && *p != '"') {
                if (*p == '\\' && p[1] != '\0') {
                    p++;
                }
                if (used + 1u < cap) {
                    out[used++] = *p;
                }
                p++;
            }
            out[used] = '\0';
            return true;
        }
        size_t used = 0;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            if (used + 1u < cap) {
                out[used++] = *p;
            }
            p++;
        }
        out[used] = '\0';
        return true;
    }
    return false;
}

static void add_unit(nx_dbus_registry *reg, const char *field, const char *kind)
{
    nx_dbus_unit *unit;
    char name[160];
    char service[128] = "";
    char state[32] = "unknown";
    char base[128];

    if (reg->count >= NX_DBUS_UNITS_MAX ||
        !nx_dbus_field(field, "name", name, sizeof(name))) {
        return;
    }
    base_name(name, base, sizeof(base));
    (void)nx_dbus_field(field, "service", service, sizeof(service));
    (void)nx_dbus_field(field, "state", state, sizeof(state));
    if (service[0] == '\0' && strcmp(kind, "service") == 0) {
        (void)snprintf(service, sizeof(service), "%s", base);
    }
    unit = &reg->units[reg->count++];
    memset(unit, 0, sizeof(*unit));
    (void)snprintf(unit->base, sizeof(unit->base), "%s", base);
    (void)snprintf(unit->kind, sizeof(unit->kind), "%s", kind);
    (void)snprintf(unit->service, sizeof(unit->service), "%s", service);
    (void)snprintf(unit->state, sizeof(unit->state), "%s", state);
    (void)snprintf(unit->name, sizeof(unit->name), "%s.%s", base,
                   strcmp(kind, "service") == 0 ? "service" :
                   strcmp(kind, "socket") == 0 ? "socket" : "timer");
    (void)nx_dbus_unit_path(unit->name, unit->path, sizeof(unit->path));
}

void nx_dbus_registry_refresh(nx_dbus_registry *reg, const char *control)
{
    char out[DBUS_IPC_MAX];
    char err[160];
    char *save = NULL;
    char *line;

    reg->count = 0;
    if (nx_dbus_ipc_request(control, "list", out, sizeof(out), err, sizeof(err)) != 0) {
        return;
    }
    for (line = strtok_r(out, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)) {
        if (strncmp(line, "SVC ", 4) == 0) {
            add_unit(reg, line, "service");
        } else if (strncmp(line, "SOCKET ", 7) == 0) {
            add_unit(reg, line, "socket");
        } else if (strncmp(line, "TIMER ", 6) == 0) {
            add_unit(reg, line, "timer");
        }
    }
    for (size_t i = 0; i < reg->count; i++) {
        char status[DBUS_IPC_MAX];

        if (nx_dbus_status(control, &reg->units[i], status, sizeof(status)) == 0) {
            (void)nx_dbus_field(status, "state", reg->units[i].state,
                                sizeof(reg->units[i].state));
            (void)nx_dbus_field(status, "service", reg->units[i].service,
                                sizeof(reg->units[i].service));
        }
    }
}

const nx_dbus_unit *nx_dbus_registry_by_path(const nx_dbus_registry *reg, const char *path)
{
    for (size_t i = 0; reg != NULL && i < reg->count; i++) {
        if (strcmp(reg->units[i].path, path) == 0) {
            return &reg->units[i];
        }
    }
    return NULL;
}

const nx_dbus_unit *nx_dbus_registry_by_name(const nx_dbus_registry *reg, const char *name)
{
    char base[128];

    if (reg == NULL || name == NULL) {
        return NULL;
    }
    base_name(name, base, sizeof(base));
    for (size_t i = 0; i < reg->count; i++) {
        if (strcmp(reg->units[i].base, base) == 0) {
            if (!suffix(name, ".socket") || strcmp(reg->units[i].kind, "socket") == 0) {
                if (!suffix(name, ".timer") || strcmp(reg->units[i].kind, "timer") == 0) {
                    return &reg->units[i];
                }
            }
        }
    }
    return NULL;
}

int nx_dbus_status(const char *control, const nx_dbus_unit *unit, char *out, size_t cap)
{
    char request[192];
    char err[160];

    (void)snprintf(request, sizeof(request), "status %s", unit->name);
    if (nx_dbus_ipc_request(control, request, out, cap, err, sizeof(err)) != 0) {
        (void)snprintf(out, cap, "ERR %s", err);
        return -1;
    }
    out[strcspn(out, "\n")] = '\0';
    return strncmp(out, "OK ", 3) == 0 ? 0 : -1;
}

bool nx_dbus_unit_is_socket(const nx_dbus_unit *unit)
{
    return unit != NULL && strcmp(unit->kind, "socket") == 0;
}
