#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "socket-config-internal.h"

#define OPT_BIND_DEVICE (1u << 0)
#define OPT_RCVBUF (1u << 1)
#define OPT_SNDBUF (1u << 2)
#define OPT_PRIORITY (1u << 3)
#define OPT_TOS (1u << 4)
#define OPT_TTL (1u << 5)
#define OPT_MARK (1u << 6)
#define OPT_KEEP_TIME (1u << 7)
#define OPT_KEEP_INT (1u << 8)
#define OPT_KEEP_CNT (1u << 9)
#define OPT_DEFER (1u << 10)
#define OPT_USER (1u << 11)
#define OPT_GROUP (1u << 12)
#define OPT_PASS_CREDENTIALS (1u << 13)
#define OPT_PASS_SECURITY (1u << 14)
#define OPT_TRIGGER_INTERVAL (1u << 15)
#define OPT_TRIGGER_BURST (1u << 16)
#define OPT_DIRECTORY_MODE (1u << 17)

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    if (diag == NULL) {
        return;
    }
    diag->line = line;
    (void)snprintf(diag->message, sizeof(diag->message), "%.255s", message);
}

static bool parse_uint(const char *s, unsigned long max, unsigned long *out)
{
    char *end = NULL;
    unsigned long v;

    if (s == NULL || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    v = strtoul(s, &end, 10);
    if (end == NULL || *end != '\0' || v > max) {
        return false;
    }
    *out = v;
    return true;
}

static bool parse_mode(const char *s, unsigned *out)
{
    char *end = NULL;
    unsigned long v;

    if (s == NULL || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    v = strtoul(s, &end, 8);
    if (end == NULL || *end != '\0' || v > 0777ul) {
        return false;
    }
    *out = (unsigned)v;
    return true;
}

static bool parse_bool(const char *s, bool *out)
{
    if (strcmp(s, "yes") == 0 || strcmp(s, "true") == 0 || strcmp(s, "1") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(s, "no") == 0 || strcmp(s, "false") == 0 || strcmp(s, "0") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool duplicate(const nx_socket_unit *unit, unsigned bit, int line,
                      nx_unit_diag *diag)
{
    if ((unit->option_mask & bit) != 0) {
        diag_set(diag, line, "duplicate socket option");
        return true;
    }
    return false;
}

int nx_socket_config_parse_option(nx_socket_unit *unit, const char *key, const char *value,
                                  int line, nx_unit_diag *diag)
{
    unsigned long v = 0;

    if (strcmp(key, "BindToDevice") == 0) {
        if (duplicate(unit, OPT_BIND_DEVICE, line, diag) || value[0] == '\0' ||
            strlen(value) >= sizeof(unit->bind_to_device)) {
            diag_set(diag, line, "invalid or duplicate BindToDevice");
            return -1;
        }
        unit->option_mask |= OPT_BIND_DEVICE;
        (void)snprintf(unit->bind_to_device, sizeof(unit->bind_to_device), "%s", value);
    } else if (strcmp(key, "ReceiveBuffer") == 0) {
        if (duplicate(unit, OPT_RCVBUF, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v) || v == 0) {
            diag_set(diag, line, "invalid or duplicate ReceiveBuffer");
            return -1;
        }
        unit->option_mask |= OPT_RCVBUF;
        unit->receive_buffer = (unsigned)v;
    } else if (strcmp(key, "SendBuffer") == 0) {
        if (duplicate(unit, OPT_SNDBUF, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v) || v == 0) {
            diag_set(diag, line, "invalid or duplicate SendBuffer");
            return -1;
        }
        unit->option_mask |= OPT_SNDBUF;
        unit->send_buffer = (unsigned)v;
    } else if (strcmp(key, "Priority") == 0) {
        if (duplicate(unit, OPT_PRIORITY, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v)) {
            diag_set(diag, line, "invalid or duplicate Priority");
            return -1;
        }
        unit->option_mask |= OPT_PRIORITY;
        unit->priority = (int)v;
        unit->priority_set = true;
    } else if (strcmp(key, "IPTOS") == 0) {
        if (duplicate(unit, OPT_TOS, line, diag) || !parse_uint(value, 255ul, &v)) {
            diag_set(diag, line, "invalid or duplicate IPTOS (0..255)");
            return -1;
        }
        unit->option_mask |= OPT_TOS;
        unit->ip_tos = (int)v;
        unit->ip_tos_set = true;
    } else if (strcmp(key, "IPTTL") == 0) {
        if (duplicate(unit, OPT_TTL, line, diag) || !parse_uint(value, 255ul, &v) ||
            v == 0) {
            diag_set(diag, line, "invalid or duplicate IPTTL (1..255)");
            return -1;
        }
        unit->option_mask |= OPT_TTL;
        unit->ip_ttl = (int)v;
        unit->ip_ttl_set = true;
    } else if (strcmp(key, "Mark") == 0) {
        if (duplicate(unit, OPT_MARK, line, diag) ||
            !parse_uint(value, (unsigned long)UINT32_MAX, &v)) {
            diag_set(diag, line, "invalid or duplicate Mark");
            return -1;
        }
        unit->option_mask |= OPT_MARK;
        unit->mark = (int)v;
        unit->mark_set = true;
    } else if (strcmp(key, "KeepAliveTimeSec") == 0) {
        if (duplicate(unit, OPT_KEEP_TIME, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v) || v == 0) {
            diag_set(diag, line, "invalid or duplicate KeepAliveTimeSec");
            return -1;
        }
        unit->option_mask |= OPT_KEEP_TIME;
        unit->keep_alive_time_sec = (unsigned)v;
    } else if (strcmp(key, "KeepAliveIntervalSec") == 0) {
        if (duplicate(unit, OPT_KEEP_INT, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v) || v == 0) {
            diag_set(diag, line, "invalid or duplicate KeepAliveIntervalSec");
            return -1;
        }
        unit->option_mask |= OPT_KEEP_INT;
        unit->keep_alive_interval_sec = (unsigned)v;
    } else if (strcmp(key, "KeepAliveCount") == 0) {
        if (duplicate(unit, OPT_KEEP_CNT, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v) || v == 0) {
            diag_set(diag, line, "invalid or duplicate KeepAliveCount");
            return -1;
        }
        unit->option_mask |= OPT_KEEP_CNT;
        unit->keep_alive_count = (unsigned)v;
    } else if (strcmp(key, "DeferAcceptSec") == 0) {
        if (duplicate(unit, OPT_DEFER, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v)) {
            diag_set(diag, line, "invalid or duplicate DeferAcceptSec");
            return -1;
        }
        unit->option_mask |= OPT_DEFER;
        unit->defer_accept_sec = (unsigned)v;
        unit->defer_accept_set = true;
    } else if (strcmp(key, "SocketUser") == 0) {
        if (duplicate(unit, OPT_USER, line, diag) || value[0] == '\0' ||
            strlen(value) >= sizeof(unit->socket_user)) {
            diag_set(diag, line, "invalid or duplicate SocketUser");
            return -1;
        }
        unit->option_mask |= OPT_USER;
        (void)snprintf(unit->socket_user, sizeof(unit->socket_user), "%s", value);
    } else if (strcmp(key, "DirectoryMode") == 0) {
        unsigned mode = 0;

        if (duplicate(unit, OPT_DIRECTORY_MODE, line, diag) ||
            !parse_mode(value, &mode)) {
            diag_set(diag, line, "invalid or duplicate DirectoryMode");
            return -1;
        }
        unit->option_mask |= OPT_DIRECTORY_MODE;
        unit->directory_mode = mode;
        unit->directory_mode_set = true;
    } else if (strcmp(key, "TriggerLimitIntervalSec") == 0) {
        if (duplicate(unit, OPT_TRIGGER_INTERVAL, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v) || v == 0) {
            diag_set(diag, line, "invalid or duplicate TriggerLimitIntervalSec");
            return -1;
        }
        unit->option_mask |= OPT_TRIGGER_INTERVAL;
        unit->trigger_limit_interval_sec = (unsigned)v;
    } else if (strcmp(key, "TriggerLimitBurst") == 0) {
        if (duplicate(unit, OPT_TRIGGER_BURST, line, diag) ||
            !parse_uint(value, (unsigned long)INT_MAX, &v) || v == 0) {
            diag_set(diag, line, "invalid or duplicate TriggerLimitBurst");
            return -1;
        }
        unit->option_mask |= OPT_TRIGGER_BURST;
        unit->trigger_limit_burst = (unsigned)v;
    } else if (strcmp(key, "PassCredentials") == 0) {
        if (duplicate(unit, OPT_PASS_CREDENTIALS, line, diag) ||
            !parse_bool(value, &unit->pass_credentials)) {
            diag_set(diag, line, "invalid or duplicate PassCredentials");
            return -1;
        }
        unit->option_mask |= OPT_PASS_CREDENTIALS;
    } else if (strcmp(key, "PassSecurity") == 0) {
        if (duplicate(unit, OPT_PASS_SECURITY, line, diag) ||
            !parse_bool(value, &unit->pass_security)) {
            diag_set(diag, line, "invalid or duplicate PassSecurity");
            return -1;
        }
        unit->option_mask |= OPT_PASS_SECURITY;
    } else if (strcmp(key, "SocketGroup") == 0) {
        if (duplicate(unit, OPT_GROUP, line, diag) || value[0] == '\0' ||
            strlen(value) >= sizeof(unit->socket_group)) {
            diag_set(diag, line, "invalid or duplicate SocketGroup");
            return -1;
        }
        unit->option_mask |= OPT_GROUP;
        (void)snprintf(unit->socket_group, sizeof(unit->socket_group), "%s", value);
    } else {
        return 0;
    }
    return 1;
}

int nx_socket_config_add_symlinks(nx_socket_unit *unit, const char *value, int line,
                                  nx_unit_diag *diag)
{
    char copy[NX_SOCKET_ADDR_MAX];
    char *save = NULL;
    char *token;

    if (strlen(value) >= sizeof(copy)) {
        diag_set(diag, line, "Symlinks= value too long");
        return -1;
    }
    (void)snprintf(copy, sizeof(copy), "%s", value);
    for (token = strtok_r(copy, " \t", &save); token != NULL;
         token = strtok_r(NULL, " \t", &save)) {
        unsigned i;

        if (token[0] != '/') {
            diag_set(diag, line, "Symlinks= requires absolute paths");
            return -1;
        }
        if (unit->symlink_count >= 4) {
            diag_set(diag, line, "too many Symlinks= entries (limit 4)");
            return -1;
        }
        for (i = 0; i < unit->symlink_count; i++) {
            if (strcmp(unit->symlinks[i], token) == 0) {
                diag_set(diag, line, "duplicate Symlinks= entry");
                return -1;
            }
        }
        (void)snprintf(unit->symlinks[unit->symlink_count], NX_SOCKET_ADDR_MAX, "%s", token);
        unit->symlink_count++;
    }
    if (unit->symlink_count == 0) {
        diag_set(diag, line, "Symlinks= requires at least one path");
        return -1;
    }
    return 0;
}
