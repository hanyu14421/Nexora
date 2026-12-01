#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "nexora/config/unit_syntax.h"
#include "socket-config-internal.h"

#include <ctype.h>
#include <dirent.h>
#include <linux/netlink.h>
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
    bool max_connections_per_source;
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

static bool valid_name(const char *s)
{
    return nx_unit_stem_valid(s);
}

/* Service= names a .service unit. Drop the optional suffix here so the
 * activation packet and runtime lookup use one canonical stem. */
static bool normalize_service_ref(const char *in, char *out, size_t cap)
{
    size_t n = strlen(in);
    size_t cut = 0;

    if (n > 8 && strcmp(in + n - 8, ".service") == 0) {
        cut = 8;
    } else if (n > 7 && strcmp(in + n - 7, ".socket") == 0) {
        return false;
    } else if (n > 6 && strcmp(in + n - 6, ".timer") == 0) {
        return false;
    }
    n -= cut;
    if (n == 0 || n >= cap) {
        return false;
    }
    memcpy(out, in, n);
    out[n] = '\0';
    return nx_unit_stem_valid(out);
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

static nx_error parse_text(char *text, size_t len, const char *source, nx_socket_unit *unit,
                           nx_unit_diag *diag)
{
    nx_syntax_reader reader;
    nx_syntax_entry entry;
    bool has_entry = false;
    nx_error syntax_err;
    section_kind section = SECTION_NONE;
    socket_seen seen;
    char fdholder_provider[NX_SOCKET_ADDR_MAX] = "";
    char fdholder_id[NX_SOCKET_NAME_MAX] = "";

    memset(&seen, 0, sizeof(seen));
    nx_syntax_reader_init(&reader, text, len);
    while ((syntax_err = nx_syntax_next(&reader, &entry, &has_entry, diag)) == NX_OK &&
           has_entry) {
        char *key = entry.key;
        char *value = entry.value;
        int lineno = entry.line;

        if (entry.kind == NX_SYNTAX_SECTION) {
            if (strcmp(entry.section, "Socket") == 0) {
                section = SECTION_SOCKET;
            } else if (strcmp(entry.section, "Unit") == 0) {
                section = SECTION_UNIT;
            } else {
                diag_set(diag, lineno,
                         "unsupported section (supported: [Unit], [Socket])");
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (section == SECTION_UNIT) {
            if (nx_socket_parse_unit_directive(unit, key, value, lineno,
                                              &seen.description, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
            continue;
        }
        if (section != SECTION_SOCKET) {
            diag_set(diag, lineno, "directive outside a section");
            return NX_ERR_PARSE;
        }
        if (strcmp(key, "ListenStream") == 0) {
            if (nx_socket_config_add_endpoint(unit, NX_SOCKET_SOURCE_BIND, NX_SOCKET_KIND_STREAM, value, NULL, NULL,
                             lineno, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(key, "ListenDatagram") == 0) {
            if (nx_socket_config_add_endpoint(unit, NX_SOCKET_SOURCE_BIND, NX_SOCKET_KIND_DATAGRAM, value, NULL,
                             NULL, lineno, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(key, "ListenSequentialPacket") == 0) {
            if (value[0] != '/') {
                diag_set(diag, lineno, "ListenSequentialPacket requires a Unix path");
                return NX_ERR_PARSE;
            }
            if (nx_socket_config_add_endpoint(unit, NX_SOCKET_SOURCE_BIND, NX_SOCKET_KIND_SEQPACKET, value, NULL,
                             NULL, lineno, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(key, "ListenFIFO") == 0) {
            if (value[0] != '/') {
                diag_set(diag, lineno, "ListenFIFO requires an absolute path");
                return NX_ERR_PARSE;
            }
            if (nx_socket_config_add_endpoint(unit, NX_SOCKET_SOURCE_BIND, NX_SOCKET_KIND_FIFO, value, NULL,
                             NULL, lineno, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(key, "ListenNetlink") == 0) {
            if (nx_socket_config_add_netlink(unit, value, lineno, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(key, "ListenSpecial") == 0) {
            if (value[0] != '/') {
                diag_set(diag, lineno, "ListenSpecial requires an absolute path");
                return NX_ERR_PARSE;
            }
            if (nx_socket_config_add_endpoint(unit, NX_SOCKET_SOURCE_BIND, NX_SOCKET_KIND_SPECIAL, value, NULL,
                             NULL, lineno, diag) != NX_OK) {
                return NX_ERR_PARSE;
            }
        } else if (strcmp(key, "ExecStartPre") == 0 || strcmp(key, "ExecStartPost") == 0 ||
                   strcmp(key, "ExecStopPre") == 0 || strcmp(key, "ExecStopPost") == 0) {
            nx_socket_exec_phase phase = NX_SOCKET_EXEC_START_PRE;

            if (strcmp(key, "ExecStartPost") == 0) {
                phase = NX_SOCKET_EXEC_START_POST;
            } else if (strcmp(key, "ExecStopPre") == 0) {
                phase = NX_SOCKET_EXEC_STOP_PRE;
            } else if (strcmp(key, "ExecStopPost") == 0) {
                phase = NX_SOCKET_EXEC_STOP_POST;
            }
            if (nx_socket_config_add_exec(unit, phase, value, lineno, diag) != NX_OK) {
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
        } else if (strcmp(key, "TimeoutStartSec") == 0) {
            unsigned v = 0;
            if (unit->timeout_start_set ||
                !parse_unsigned(value, 3600u, &v) || v == 0) {
                diag_set(diag, lineno, "invalid or duplicate TimeoutStartSec (1..3600)");
                return NX_ERR_PARSE;
            }
            unit->timeout_start_set = true;
            unit->timeout_start_sec = v;
        } else if (strcmp(key, "TimeoutStopSec") == 0) {
            unsigned v = 0;
            if (unit->timeout_stop_set ||
                !parse_unsigned(value, 3600u, &v) || v == 0) {
                diag_set(diag, lineno, "invalid or duplicate TimeoutStopSec (1..3600)");
                return NX_ERR_PARSE;
            }
            unit->timeout_stop_set = true;
            unit->timeout_stop_sec = v;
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
            char normalized[NX_UNIT_NAME_MAX];
            if (seen.service ||
                !normalize_service_ref(value, normalized, sizeof(normalized))) {
                diag_set(diag, lineno, "invalid or duplicate Service (must name a .service unit)");
                return NX_ERR_PARSE;
            }
            seen.service = true;
            (void)snprintf(unit->service, sizeof(unit->service), "%s", normalized);
        } else if (strcmp(key, "FdHolder") == 0) {
            if (seen.fdholder || value[0] == '\0' || strlen(value) >= sizeof(fdholder_provider)) {
                diag_set(diag, lineno, "invalid or duplicate FdHolder");
                return NX_ERR_PARSE;
            }
            seen.fdholder = true;
            nx_syntax_copy_value(fdholder_provider, sizeof(fdholder_provider), value);
        } else if (strcmp(key, "FdHolderId") == 0) {
            if (seen.fdholder_id || !valid_name(value) || strlen(value) >= sizeof(fdholder_id)) {
                diag_set(diag, lineno, "invalid or duplicate FdHolderId");
                return NX_ERR_PARSE;
            }
            seen.fdholder_id = true;
            nx_syntax_copy_value(fdholder_id, sizeof(fdholder_id), value);
        } else if (strcmp(key, "LogDirectory") == 0) {
            if (seen.log_dir || value[0] != '/' || strlen(value) >= sizeof(unit->log_dir)) {
                diag_set(diag, lineno, "invalid or duplicate LogDirectory (absolute path)");
                return NX_ERR_PARSE;
            }
            seen.log_dir = true;
            nx_syntax_copy_value(unit->log_dir, sizeof(unit->log_dir), value);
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
        } else if (strcmp(key, "MaxConnectionsPerSource") == 0) {
            unsigned v = 0;
            if (seen.max_connections_per_source ||
                !parse_unsigned(value, NX_SOCKET_PER_SOURCE_MAX, &v) || v == 0) {
                diag_set(diag, lineno,
                         "invalid or duplicate MaxConnectionsPerSource (1..1024)");
                return NX_ERR_PARSE;
            }
            seen.max_connections_per_source = true;
            unit->max_connections_per_source = v;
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
            nx_syntax_copy_value(unit->fd_name, sizeof(unit->fd_name), value);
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
        } else if (strcmp(key, "Symlinks") == 0) {
            if (nx_socket_config_add_symlinks(unit, value, lineno, diag) != 0) {
                return NX_ERR_PARSE;
            }
        } else {
            int handled = nx_socket_config_parse_option(unit, key, value, lineno, diag);

            if (handled < 0) {
                return NX_ERR_PARSE;
            }
            if (handled == 0) {
                char msg[160];
                (void)snprintf(msg, sizeof(msg), "unsupported [Socket] directive '%s'", key);
                diag_set(diag, lineno, msg);
                return NX_ERR_PARSE;
            }
        }
    }
    if (syntax_err != NX_OK) {
        return syntax_err;
    }
    if ((fdholder_provider[0] == '\0') != (fdholder_id[0] == '\0')) {
        diag_set(diag, 0, "FdHolder and FdHolderId must be set together");
        return NX_ERR_PARSE;
    }
    if (fdholder_provider[0] != '\0') {
        if (nx_socket_config_add_endpoint(unit, NX_SOCKET_SOURCE_FDHOLDER, NX_SOCKET_KIND_ANY, "", fdholder_provider,
                         fdholder_id, 0, diag) != NX_OK) {
            return NX_ERR_PARSE;
        }
    }
    if (unit->endpoint_count == 0) {
        diag_set(diag, 0, "socket unit needs ListenStream/ListenDatagram/ListenSequentialPacket/ListenFIFO/ListenNetlink/ListenSpecial or FdHolder/FdHolderId");
        return NX_ERR_PARSE;
    }
    if (unit->accept && (count_kind(unit, NX_SOCKET_KIND_DATAGRAM) > 0 ||
                         count_kind(unit, NX_SOCKET_KIND_FIFO) > 0 ||
                         count_kind(unit, NX_SOCKET_KIND_NETLINK) > 0 ||
                         count_kind(unit, NX_SOCKET_KIND_SPECIAL) > 0)) {
        diag_set(diag, 0, "Accept=yes is only valid with stream/sequential packet endpoints");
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
    if (seen.max_connections_per_source && !unit->accept) {
        diag_set(diag, 0, "MaxConnectionsPerSource= requires Accept=yes");
        return NX_ERR_PARSE;
    }
    if (unit->broadcast && count_kind(unit, NX_SOCKET_KIND_DATAGRAM) == 0) {
        diag_set(diag, 0, "Broadcast=yes requires ListenDatagram");
        return NX_ERR_PARSE;
    }
    if ((unit->keep_alive_time_sec != 0 || unit->keep_alive_interval_sec != 0 ||
         unit->keep_alive_count != 0) && !unit->keep_alive) {
        diag_set(diag, 0, "KeepAliveTimeSec/IntervalSec/Count require KeepAlive=yes");
        return NX_ERR_PARSE;
    }
    if (unit->defer_accept_set &&
        (!unit->accept || count_kind(unit, NX_SOCKET_KIND_STREAM) == 0 ||
         has_unix_stream_endpoint(unit))) {
        diag_set(diag, 0, "DeferAcceptSec requires Accept=yes and a TCP stream endpoint");
        return NX_ERR_PARSE;
    }
    if ((unit->pass_credentials || unit->pass_security) && !has_unix_path_endpoint(unit)) {
        diag_set(diag, 0, "PassCredentials/PassSecurity require a Unix path endpoint");
        return NX_ERR_PARSE;
    }
    if ((unit->socket_user[0] != '\0' || unit->socket_group[0] != '\0') &&
        !has_unix_path_endpoint(unit)) {
        diag_set(diag, 0, "SocketUser/SocketGroup require a Unix path endpoint");
        return NX_ERR_PARSE;
    }
    if ((unit->bind_to_device[0] != '\0' || unit->receive_buffer != 0 ||
         unit->send_buffer != 0 || unit->priority_set || unit->ip_tos_set ||
         unit->ip_ttl_set || unit->mark_set) && !has_socket_endpoint(unit)) {
        diag_set(diag, 0, "socket options require a stream/datagram/seqpacket/netlink endpoint");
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
    if (!nx_unit_stem_valid(name)) {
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
    unit->directory_mode = 0755;
    unit->max_connections = NX_SOCKET_CONNECTION_MAX;
    unit->trigger_limit_interval_sec = NX_SOCKET_TRIGGER_DEFAULT_INTERVAL_SEC;
    unit->trigger_limit_burst = NX_SOCKET_TRIGGER_DEFAULT_BURST;
    unit->timeout_start_sec = 5;
    unit->timeout_stop_sec = 5;
    unit->ipv6_only = 0;
    (void)snprintf(unit->fd_name, sizeof(unit->fd_name), "%s", name);
    return parse_text(text, len, path, unit, diag);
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
