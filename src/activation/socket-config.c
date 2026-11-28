#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nexora/common/io.h"

#define NX_SOCKET_TEXT_MAX 32768

typedef enum { SECTION_NONE = 0, SECTION_UNIT, SECTION_SOCKET } section_kind;

typedef struct {
    bool backlog;
    bool mode;
    bool service;
    bool fdholder;
    bool fdholder_id;
    bool log_dir;
    bool accept;
    bool description;
    bool max_connections;
    bool handoff;
    bool fd_name;
    bool reuse_port;
    bool keep_alive;
    bool no_delay;
    bool free_bind;
    bool broadcast;
    bool ipv6_only;
} socket_seen;

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    if (diag == NULL) {
        return;
    }
    diag->line = line;
    (void)snprintf(diag->message, sizeof(diag->message), "%.255s", message);
}

static char *trim(char *s)
{
    char *end;

    while (*s != '\0' && isspace((unsigned char)*s)) {
        s++;
    }
    end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) {
        end--;
    }
    *end = '\0';
    return s;
}

static bool valid_name(const char *s)
{
    const char *p;

    if (s == NULL || s[0] == '\0' || s[0] == '.') {
        return false;
    }
    for (p = s; *p != '\0'; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '-' || *p == '.' || *p == '@')) {
            return false;
        }
    }
    return true;
}

static bool parse_unsigned(const char *s, unsigned max, unsigned *out)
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

static bool parse_mode(const char *s, unsigned *out)
{
    char *end = NULL;
    unsigned long v;

    if (s == NULL || s[0] == '\0' || s[0] == '-') {
        return false;
    }
    v = strtoul(s, &end, 8);
    if (end == NULL || *end != '\0' || v > 0777u) {
        return false;
    }
    *out = (unsigned)v;
    return true;
}

static nx_error add_endpoint(nx_socket_unit *unit, nx_socket_source source, nx_socket_kind kind,
                             const char *address, const char *provider, const char *provider_id,
                             int line, nx_unit_diag *diag)
{
    size_t i;
    size_t same_kind = 0;

    if (unit->endpoint_count >= NX_SOCKET_ENDPOINT_MAX) {
        diag_set(diag, line, "too many socket endpoints (limit 8 per unit)");
        return NX_ERR_PARSE;
    }
    for (i = 0; i < unit->endpoint_count; i++) {
        nx_socket_endpoint *e = &unit->endpoints[i];
        if (e->kind == kind) {
            same_kind++;
        }
        if (e->source == source && e->kind == kind && e->kind != NX_SOCKET_KIND_ANY &&
            strcmp(e->address, address) == 0 && strcmp(e->provider, provider) == 0 &&
            strcmp(e->provider_id, provider_id) == 0) {
            diag_set(diag, line, "duplicate socket endpoint");
            return NX_ERR_PARSE;
        }
    }
    if (kind != NX_SOCKET_KIND_ANY && same_kind >= NX_SOCKET_LISTEN_MAX) {
        diag_set(diag, line, "too many listen addresses of one kind (limit 4)");
        return NX_ERR_PARSE;
    }
    unit->endpoints[unit->endpoint_count].source = source;
    unit->endpoints[unit->endpoint_count].kind = kind;
    (void)snprintf(unit->endpoints[unit->endpoint_count].address, NX_SOCKET_ADDR_MAX, "%s",
                   address == NULL ? "" : address);
    (void)snprintf(unit->endpoints[unit->endpoint_count].provider, NX_SOCKET_ADDR_MAX, "%s",
                   provider == NULL ? "" : provider);
    (void)snprintf(unit->endpoints[unit->endpoint_count].provider_id, NX_SOCKET_NAME_MAX, "%s",
                   provider_id == NULL ? "" : provider_id);
    unit->endpoint_count++;
    return NX_OK;
}

static size_t count_kind(const nx_socket_unit *unit, nx_socket_kind kind)
{
    size_t i;
    size_t n = 0;
    for (i = 0; i < unit->endpoint_count; i++) {
        if (unit->endpoints[i].kind == kind) {
            n++;
        }
    }
    return n;
}

static nx_error parse_text(char *text, const char *source, nx_socket_unit *unit,
                           nx_unit_diag *diag)
{
    char *save = NULL;
    char *line;
    int lineno = 0;
    section_kind section = SECTION_NONE;
    socket_seen seen;
    char fdholder_provider[NX_SOCKET_ADDR_MAX] = "";
    char fdholder_id[NX_SOCKET_NAME_MAX] = "";

    memset(&seen, 0, sizeof(seen));
    for (line = strtok_r(text, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)) {
        char *s;
        char *eq;
        char *key;
        char *value;

        lineno++;
        if (strchr(line, '\r') != NULL) {
            *strchr(line, '\r') = '\0';
        }
        s = trim(line);
        if (s[0] == '\0' || s[0] == '#' || s[0] == ';') {
            continue;
        }
        if (s[0] == '[') {
            size_t n = strlen(s);
            if (n < 3 || s[n - 1] != ']') {
                diag_set(diag, lineno, "malformed section header");
                return NX_ERR_PARSE;
            }
            s[n - 1] = '\0';
            if (strcmp(s + 1, "Socket") == 0) {
                section = SECTION_SOCKET;
            } else if (strcmp(s + 1, "Unit") == 0) {
                section = SECTION_UNIT;
            } else {
                diag_set(diag, lineno, "unsupported section (supported: [Unit], [Socket])");
                return NX_ERR_PARSE;
            }
            continue;
        }
        eq = strchr(s, '=');
        if (eq == NULL) {
            diag_set(diag, lineno, "expected Key=Value");
            return NX_ERR_PARSE;
        }
        *eq = '\0';
        key = trim(s);
        value = trim(eq + 1);
        if (section == SECTION_UNIT) {
            if (strcmp(key, "Description") == 0) {
                if (seen.description || value[0] == '\0' || strlen(value) >= sizeof(unit->description)) {
                    diag_set(diag, lineno, "invalid or duplicate Description");
                    return NX_ERR_PARSE;
                }
                seen.description = true;
                (void)snprintf(unit->description, sizeof(unit->description), "%s", value);
            } else {
                char msg[160];
                (void)snprintf(msg, sizeof(msg), "unsupported [Unit] directive '%s'", key);
                diag_set(diag, lineno, msg);
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (section != SECTION_SOCKET) {
            diag_set(diag, lineno, "directive outside a section");
            return NX_ERR_PARSE;
        }
        if (strcmp(key, "ListenStream") == 0) {
            if (add_endpoint(unit, NX_SOCKET_SOURCE_BIND, NX_SOCKET_KIND_STREAM, value, NULL, NULL,
                             lineno, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(key, "ListenDatagram") == 0) {
            if (add_endpoint(unit, NX_SOCKET_SOURCE_BIND, NX_SOCKET_KIND_DATAGRAM, value, NULL,
                             NULL, lineno, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(key, "Backlog") == 0) {
            unsigned v = 0;
            if (seen.backlog || !parse_unsigned(value, 65535u, &v) || v == 0) {
                diag_set(diag, lineno, "invalid or duplicate Backlog");
                return NX_ERR_PARSE;
            }
            seen.backlog = true;
            unit->backlog = v;
        } else if (strcmp(key, "SocketMode") == 0) {
            unsigned v = 0;
            if (seen.mode || !parse_mode(value, &v)) {
                diag_set(diag, lineno, "invalid or duplicate SocketMode");
                return NX_ERR_PARSE;
            }
            seen.mode = true;
            unit->mode = v;
            unit->mode_set = true;
        } else if (strcmp(key, "Service") == 0) {
            if (seen.service || !valid_name(value) || strlen(value) >= NX_UNIT_NAME_MAX) {
                diag_set(diag, lineno, "invalid or duplicate Service");
                return NX_ERR_PARSE;
            }
            seen.service = true;
            (void)snprintf(unit->service, sizeof(unit->service), "%s", value);
        } else if (strcmp(key, "FdHolder") == 0) {
            if (seen.fdholder || value[0] == '\0' || strlen(value) >= sizeof(fdholder_provider)) {
                diag_set(diag, lineno, "invalid or duplicate FdHolder");
                return NX_ERR_PARSE;
            }
            seen.fdholder = true;
            (void)snprintf(fdholder_provider, sizeof(fdholder_provider), "%s", value);
        } else if (strcmp(key, "FdHolderId") == 0) {
            if (seen.fdholder_id || !valid_name(value) || strlen(value) >= sizeof(fdholder_id)) {
                diag_set(diag, lineno, "invalid or duplicate FdHolderId");
                return NX_ERR_PARSE;
            }
            seen.fdholder_id = true;
            (void)snprintf(fdholder_id, sizeof(fdholder_id), "%s", value);
        } else if (strcmp(key, "LogDirectory") == 0) {
            if (seen.log_dir || value[0] != '/' || strlen(value) >= sizeof(unit->log_dir)) {
                diag_set(diag, lineno, "invalid or duplicate LogDirectory (absolute path)");
                return NX_ERR_PARSE;
            }
            seen.log_dir = true;
            (void)snprintf(unit->log_dir, sizeof(unit->log_dir), "%s", value);
        } else if (strcmp(key, "Accept") == 0) {
            bool v = false;
            if (seen.accept || !parse_bool(value, &v)) {
                diag_set(diag, lineno, "invalid or duplicate Accept");
                return NX_ERR_PARSE;
            }
            seen.accept = true;
            unit->accept = v;
        } else if (strcmp(key, "MaxConnections") == 0) {
            unsigned v = 0;
            if (seen.max_connections || !parse_unsigned(value, NX_SOCKET_CONNECTION_MAX, &v) || v == 0) {
                diag_set(diag, lineno, "invalid or duplicate MaxConnections (1..8)");
                return NX_ERR_PARSE;
            }
            seen.max_connections = true;
            unit->max_connections = v;
        } else if (strcmp(key, "Handoff") == 0) {
            if (seen.handoff || (strcmp(value, "systemd") != 0 && strcmp(value, "s6") != 0)) {
                diag_set(diag, lineno, "invalid or duplicate Handoff (systemd|s6)");
                return NX_ERR_PARSE;
            }
            seen.handoff = true;
            unit->layout = strcmp(value, "s6") == 0 ? NX_FD_LAYOUT_S6
                                           : NX_FD_LAYOUT_SYSTEMD;
        } else if (strcmp(key, "FileDescriptorName") == 0) {
            if (seen.fd_name || !valid_name(value) || strlen(value) >= NX_SOCKET_NAME_MAX) {
                diag_set(diag, lineno, "invalid or duplicate FileDescriptorName");
                return NX_ERR_PARSE;
            }
            seen.fd_name = true;
            (void)snprintf(unit->fd_name, sizeof(unit->fd_name), "%s", value);
        } else if (strcmp(key, "ReusePort") == 0) {
            if (seen.reuse_port || !parse_bool(value, &unit->reuse_port)) {
                diag_set(diag, lineno, "invalid or duplicate ReusePort");
                return NX_ERR_PARSE;
            }
            seen.reuse_port = true;
        } else if (strcmp(key, "KeepAlive") == 0) {
            if (seen.keep_alive || !parse_bool(value, &unit->keep_alive)) {
                diag_set(diag, lineno, "invalid or duplicate KeepAlive");
                return NX_ERR_PARSE;
            }
            seen.keep_alive = true;
        } else if (strcmp(key, "NoDelay") == 0) {
            if (seen.no_delay || !parse_bool(value, &unit->no_delay)) {
                diag_set(diag, lineno, "invalid or duplicate NoDelay");
                return NX_ERR_PARSE;
            }
            seen.no_delay = true;
        } else if (strcmp(key, "FreeBind") == 0) {
            if (seen.free_bind || !parse_bool(value, &unit->free_bind)) {
                diag_set(diag, lineno, "invalid or duplicate FreeBind");
                return NX_ERR_PARSE;
            }
            seen.free_bind = true;
        } else if (strcmp(key, "Broadcast") == 0) {
            if (seen.broadcast || !parse_bool(value, &unit->broadcast)) {
                diag_set(diag, lineno, "invalid or duplicate Broadcast");
                return NX_ERR_PARSE;
            }
            seen.broadcast = true;
        } else if (strcmp(key, "BindIPv6Only") == 0) {
            int v;
            if (seen.ipv6_only) {
                diag_set(diag, lineno, "duplicate BindIPv6Only");
                return NX_ERR_PARSE;
            }
            if (strcmp(value, "both") == 0) {
                v = 0;
            } else if (strcmp(value, "ipv6-only") == 0) {
                v = 1;
            } else {
                diag_set(diag, lineno, "unsupported BindIPv6Only (both|ipv6-only)");
                return NX_ERR_PARSE;
            }
            seen.ipv6_only = true;
            unit->ipv6_only = v;
        } else {
            char msg[160];
            (void)snprintf(msg, sizeof(msg), "unsupported [Socket] directive '%s'", key);
            diag_set(diag, lineno, msg);
            return NX_ERR_PARSE;
        }
    }
    if ((fdholder_provider[0] == '\0') != (fdholder_id[0] == '\0')) {
        diag_set(diag, 0, "FdHolder and FdHolderId must be set together");
        return NX_ERR_PARSE;
    }
    if (fdholder_provider[0] != '\0') {
        if (add_endpoint(unit, NX_SOCKET_SOURCE_FDHOLDER, NX_SOCKET_KIND_ANY, "", fdholder_provider,
                         fdholder_id, 0, diag) != NX_OK) {
            return NX_ERR_PARSE;
        }
    }
    if (unit->endpoint_count == 0) {
        diag_set(diag, 0, "socket unit needs ListenStream/ListenDatagram or FdHolder/FdHolderId");
        return NX_ERR_PARSE;
    }
    if (unit->accept && count_kind(unit, NX_SOCKET_KIND_DATAGRAM) > 0) {
        diag_set(diag, 0, "Accept=yes is only valid with stream endpoints");
        return NX_ERR_PARSE;
    }
    if (seen.handoff && !unit->accept) {
        diag_set(diag, 0, "Handoff= requires Accept=yes");
        return NX_ERR_PARSE;
    }
    if (seen.max_connections && !unit->accept) {
        diag_set(diag, 0, "MaxConnections= requires Accept=yes");
        return NX_ERR_PARSE;
    }
    if (unit->broadcast && count_kind(unit, NX_SOCKET_KIND_DATAGRAM) == 0) {
        diag_set(diag, 0, "Broadcast=yes requires ListenDatagram");
        return NX_ERR_PARSE;
    }
    (void)source;
    return NX_OK;
}

static void name_from_path(const char *path, char *name, size_t cap)
{
    const char *base = strrchr(path, '/');
    size_t len;

    base = base == NULL ? path : base + 1;
    len = strlen(base);
    if (len > 7 && strcmp(base + len - 7, ".socket") == 0) {
        len -= 7;
    }
    if (len >= cap) {
        len = cap - 1;
    }
    memcpy(name, base, len);
    name[len] = '\0';
}

void nx_activation_init(nx_activation *act)
{
    if (act != NULL) {
        memset(act, 0, sizeof(*act));
    }
}

const char *nx_activation_error(const nx_activation *act)
{
    return act == NULL ? "" : act->last_error;
}

nx_error nx_socket_unit_parse_file(const char *path, nx_socket_unit *unit, nx_unit_diag *diag)
{
    char text[NX_SOCKET_TEXT_MAX];
    size_t len = 0;
    char name[NX_SOCKET_NAME_MAX];
    nx_error err;

    if (diag != NULL) {
        diag->line = 0;
        diag->message[0] = '\0';
    }
    if (path == NULL || unit == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    name_from_path(path, name, sizeof(name));
    if (!valid_name(name)) {
        diag_set(diag, 0, "invalid socket file name");
        return NX_ERR_PARSE;
    }
    err = nx_io_read_file(NULL, path, text, sizeof(text), &len);
    if (err != NX_OK) {
        diag_set(diag, 0, "cannot read socket file");
        return err;
    }
    memset(unit, 0, sizeof(*unit));
    (void)snprintf(unit->name, sizeof(unit->name), "%s", name);
    (void)snprintf(unit->service, sizeof(unit->service), "%s", name);
    unit->backlog = 128;
    unit->mode = 0660;
    unit->max_connections = NX_SOCKET_CONNECTION_MAX;
    unit->ipv6_only = 0;
    (void)snprintf(unit->fd_name, sizeof(unit->fd_name), "%s", name);
    return parse_text(text, path, unit, diag);
}

nx_error nx_activation_load_dir(nx_activation *act, const char *dir, nx_unit_diag *diag)
{
    DIR *d;
    struct dirent *ent;
    char path[NX_PATH_MAX];

    if (act == NULL || dir == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_activation_init(act);
    d = opendir(dir);
    if (d == NULL) {
        diag_set(diag, 0, "cannot open socket directory");
        return NX_ERR_IO;
    }
    while ((ent = readdir(d)) != NULL) {
        size_t n = strlen(ent->d_name);
        size_t i;

        if (n <= 7 || strcmp(ent->d_name + n - 7, ".socket") != 0) {
            continue;
        }
        if (act->unit_count >= NX_SOCKET_UNIT_MAX) {
            closedir(d);
            diag_set(diag, 0, "too many socket units (limit 8)");
            return NX_ERR_PARSE;
        }
        (void)snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        if (nx_socket_unit_parse_file(path, &act->units[act->unit_count], diag) != NX_OK) {
            char msg[300];
            int line = diag == NULL ? 0 : diag->line;
            (void)snprintf(msg, sizeof(msg), "%s: %s", ent->d_name, nx_unit_diag_message(diag));
            diag_set(diag, line, msg);
            closedir(d);
            return NX_ERR_PARSE;
        }
        for (i = 0; i < act->unit_count; i++) {
            if (strcmp(act->units[i].name, act->units[act->unit_count].name) == 0) {
                closedir(d);
                diag_set(diag, 0, "duplicate socket unit name");
                return NX_ERR_PARSE;
            }
        }
        act->unit_count++;
    }
    closedir(d);
    return NX_OK;
}
