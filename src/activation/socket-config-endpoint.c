#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"

#include <linux/netlink.h>
#include <stdio.h>
#include <string.h>

#include "socket-config-internal.h"

static void diag_set(nx_unit_diag *diag, int line, const char *message)
{
    if (diag == NULL) {
        return;
    }
    diag->line = line;
    (void)snprintf(diag->message, sizeof(diag->message), "%.255s", message);
}

static bool parse_netlink_family(const char *s, int *out)
{
    static const struct {
        const char *name;
        int value;
    } families[] = {
        {"route", NETLINK_ROUTE},
        {"usersock", NETLINK_USERSOCK},
        {"firewall", NETLINK_FIREWALL},
        {"inet-diag", NETLINK_INET_DIAG},
        {"netfilter", NETLINK_NETFILTER},
        {"kobject-uevent", NETLINK_KOBJECT_UEVENT},
        {"generic", NETLINK_GENERIC},
        {"audit", NETLINK_AUDIT},
#ifdef NETLINK_SOCK_DIAG
        {"sock-diag", NETLINK_SOCK_DIAG},
#endif
#ifdef NETLINK_NFLOG
        {"nf-log", NETLINK_NFLOG},
#endif
#ifdef NETLINK_XFRM
        {"xfrm", NETLINK_XFRM},
#endif
#ifdef NETLINK_SELNL
        {"selnl", NETLINK_SELNL},
#endif
#ifdef NETLINK_IP6_FW
        {"ip6-fw", NETLINK_IP6_FW},
#endif
#ifdef NETLINK_DNRTMSG
        {"dnrtmsg", NETLINK_DNRTMSG},
#endif
#ifdef NETLINK_SCSITRANSPORT
        {"scsi-transport", NETLINK_SCSITRANSPORT},
#endif
#ifdef NETLINK_ECMD
        {"ecmd", NETLINK_ECMD},
#endif
#ifdef NETLINK_RDMA
        {"rdma", NETLINK_RDMA},
#endif
#ifdef NETLINK_CRYPTO
        {"crypto", NETLINK_CRYPTO},
#endif
#ifdef NETLINK_SMC
        {"smc", NETLINK_SMC},
#endif
#ifdef NETLINK_NETFILTER
        {"nft", NETLINK_NETFILTER},
#endif
    };
    size_t i;

    for (i = 0; i < sizeof(families) / sizeof(families[0]); i++) {
        if (strcmp(s, families[i].name) == 0) {
            *out = families[i].value;
            return true;
        }
    }
    return false;
}

bool has_socket_endpoint(const nx_socket_unit *unit)
{
    size_t i;

    for (i = 0; i < unit->endpoint_count; i++) {
        nx_socket_kind kind = unit->endpoints[i].kind;

        if (kind == NX_SOCKET_KIND_STREAM || kind == NX_SOCKET_KIND_DATAGRAM ||
            kind == NX_SOCKET_KIND_SEQPACKET || kind == NX_SOCKET_KIND_NETLINK) {
            return true;
        }
    }
    return false;
}

bool has_unix_path_endpoint(const nx_socket_unit *unit)
{
    size_t i;

    for (i = 0; i < unit->endpoint_count; i++) {
        const nx_socket_endpoint *e = &unit->endpoints[i];

        if (e->address[0] == '/' &&
            (e->kind == NX_SOCKET_KIND_STREAM || e->kind == NX_SOCKET_KIND_DATAGRAM ||
             e->kind == NX_SOCKET_KIND_SEQPACKET || e->kind == NX_SOCKET_KIND_FIFO)) {
            return true;
        }
    }
    return false;
}

bool has_unix_stream_endpoint(const nx_socket_unit *unit)
{
    size_t i;

    for (i = 0; i < unit->endpoint_count; i++) {
        const nx_socket_endpoint *e = &unit->endpoints[i];

        if (e->kind == NX_SOCKET_KIND_STREAM && e->address[0] == '/') {
            return true;
        }
    }
    return false;
}

nx_error nx_socket_config_add_endpoint(nx_socket_unit *unit, nx_socket_source source, nx_socket_kind kind,
                             const char *address, const char *provider, const char *provider_id,
                             int line, nx_unit_diag *diag)
{
    size_t i;
    size_t same_kind = 0;
    const char *address_text = address == NULL ? "" : address;
    const char *provider_text = provider == NULL ? "" : provider;
    const char *provider_id_text = provider_id == NULL ? "" : provider_id;

    if (source == NX_SOCKET_SOURCE_BIND && address_text[0] == '\0') {
        diag_set(diag, line, "empty socket address");
        return NX_ERR_PARSE;
    }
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
            strcmp(e->address, address_text) == 0 && strcmp(e->provider, provider_text) == 0 &&
            strcmp(e->provider_id, provider_id_text) == 0) {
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
                   address_text);
    (void)snprintf(unit->endpoints[unit->endpoint_count].provider, NX_SOCKET_ADDR_MAX, "%s",
                   provider_text);
    (void)snprintf(unit->endpoints[unit->endpoint_count].provider_id, NX_SOCKET_NAME_MAX, "%s",
                   provider_id_text);
    unit->endpoint_count++;
    return NX_OK;
}

nx_error nx_socket_config_add_netlink(nx_socket_unit *unit, const char *value, int line,
                                    nx_unit_diag *diag)
{
    char family_text[32];
    unsigned protocol = 0;
    char extra = '\0';
    int family = 0;
    nx_error err;

    if (sscanf(value, "%31s %u %c", family_text, &protocol, &extra) != 2 ||
        !parse_netlink_family(family_text, &family) || protocol > 255u) {
        diag_set(diag, line, "invalid ListenNetlink (family protocol)");
        return NX_ERR_PARSE;
    }
    err = nx_socket_config_add_endpoint(unit, NX_SOCKET_SOURCE_BIND, NX_SOCKET_KIND_NETLINK, value, NULL, NULL,
                       line, diag);
    if (err != NX_OK) {
        return err;
    }
    unit->endpoints[unit->endpoint_count - 1].netlink_family = family;
    unit->endpoints[unit->endpoint_count - 1].netlink_groups = (int)protocol;
    return NX_OK;
}

