#ifndef NEXORA_DBUS_MODEL_H
#define NEXORA_DBUS_MODEL_H

#include <stdbool.h>
#include <stddef.h>

#define NX_DBUS_UNITS_MAX 64
#define DBUS_IPC_MAX 8192

typedef struct {
    char base[128];
    char name[160];
    char kind[16];
    char service[128];
    char state[32];
    char path[300];
} nx_dbus_unit;

typedef struct {
    nx_dbus_unit units[NX_DBUS_UNITS_MAX];
    size_t count;
} nx_dbus_registry;

const char *nx_dbus_unit_path(const char *name, char *out, size_t cap);
void nx_dbus_registry_refresh(nx_dbus_registry *reg, const char *control);
const nx_dbus_unit *nx_dbus_registry_by_path(const nx_dbus_registry *reg, const char *path);
const nx_dbus_unit *nx_dbus_registry_by_name(const nx_dbus_registry *reg, const char *name);
bool nx_dbus_field(const char *line, const char *key, char *out, size_t cap);
int nx_dbus_status(const char *control, const nx_dbus_unit *unit, char *out, size_t cap);
bool nx_dbus_unit_is_socket(const nx_dbus_unit *unit);

#endif
