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
