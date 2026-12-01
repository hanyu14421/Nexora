#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "nexora/activation/socket.h"
#include "socket-internal.h"

#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

#ifndef SO_MARK
#define SO_MARK 36
#endif
#ifndef SO_PASSSEC
#define SO_PASSSEC 34
#endif

static nx_error fail(char *err, size_t cap, const char *option, const char *addr)
{
    (void)snprintf(err, cap, "%s failed for %s: %s", option, addr, strerror(errno));
    return NX_ERR_IO;
}

static bool inet_family(int family)
{
    return family == AF_INET || family == AF_INET6;
}

nx_error nx_socket_apply_options(const nx_socket_unit *unit, int fd, int family, int type,
                                 const char *addr, char *err, size_t cap)
{
    int one = 1;

    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (unit->reuse_port && setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one)) != 0) {
        return fail(err, cap, "SO_REUSEPORT", addr);
    }
    if (unit->keep_alive && setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one)) != 0) {
        return fail(err, cap, "SO_KEEPALIVE", addr);
    }
    if (unit->no_delay && type == SOCK_STREAM && inet_family(family) &&
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) != 0) {
        return fail(err, cap, "TCP_NODELAY", addr);
    }
    if (unit->free_bind && family == AF_INET &&
        setsockopt(fd, IPPROTO_IP, IP_FREEBIND, &one, sizeof(one)) != 0) {
        return fail(err, cap, "IP_FREEBIND", addr);
    }
    if (unit->broadcast && setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one)) != 0) {
        return fail(err, cap, "SO_BROADCAST", addr);
    }
    if (family == AF_INET6) {
        int v6only = unit->ipv6_only ? 1 : 0;
        if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) != 0) {
            return fail(err, cap, "IPV6_V6ONLY", addr);
        }
    }
    if (family == AF_UNIX && unit->pass_credentials &&
        setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &one, sizeof(one)) != 0) {
        return fail(err, cap, "SO_PASSCRED", addr);
    }
    if (family == AF_UNIX && unit->pass_security &&
        setsockopt(fd, SOL_SOCKET, SO_PASSSEC, &one, sizeof(one)) != 0) {
        return fail(err, cap, "SO_PASSSEC", addr);
    }
    if (unit->bind_to_device[0] != '\0' &&
        setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, unit->bind_to_device,
                   (socklen_t)(strlen(unit->bind_to_device) + 1)) != 0) {
        return fail(err, cap, "SO_BINDTODEVICE", addr);
    }
    if (unit->receive_buffer != 0) {
        int value = (int)unit->receive_buffer;
        if (setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &value, sizeof(value)) != 0) {
            return fail(err, cap, "SO_RCVBUF", addr);
        }
    }
    if (unit->send_buffer != 0) {
        int value = (int)unit->send_buffer;
        if (setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &value, sizeof(value)) != 0) {
            return fail(err, cap, "SO_SNDBUF", addr);
        }
    }
    if (unit->priority_set) {
        int value = unit->priority;
        if (setsockopt(fd, SOL_SOCKET, SO_PRIORITY, &value, sizeof(value)) != 0) {
            return fail(err, cap, "SO_PRIORITY", addr);
        }
    }
    if (unit->mark_set) {
        int value = unit->mark;
        if (setsockopt(fd, SOL_SOCKET, SO_MARK, &value, sizeof(value)) != 0) {
            return fail(err, cap, "SO_MARK", addr);
        }
    }
    if (unit->ip_tos_set && inet_family(family)) {
        int value = unit->ip_tos;
        int level = family == AF_INET6 ? IPPROTO_IPV6 : IPPROTO_IP;
        int name = family == AF_INET6 ? IPV6_TCLASS : IP_TOS;
        if (setsockopt(fd, level, name, &value, sizeof(value)) != 0) {
            return fail(err, cap, family == AF_INET6 ? "IPV6_TCLASS" : "IP_TOS", addr);
        }
    }
    if (unit->ip_ttl_set && inet_family(family)) {
        int value = unit->ip_ttl;
        int level = family == AF_INET6 ? IPPROTO_IPV6 : IPPROTO_IP;
        int name = family == AF_INET6 ? IPV6_UNICAST_HOPS : IP_TTL;
        if (setsockopt(fd, level, name, &value, sizeof(value)) != 0) {
            return fail(err, cap, family == AF_INET6 ? "IPV6_UNICAST_HOPS" : "IP_TTL", addr);
        }
    }
    if (type == SOCK_STREAM && inet_family(family) && unit->keep_alive) {
        if (unit->keep_alive_time_sec != 0) {
            int value = (int)unit->keep_alive_time_sec;
            if (setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &value, sizeof(value)) != 0) {
                return fail(err, cap, "TCP_KEEPIDLE", addr);
            }
        }
        if (unit->keep_alive_interval_sec != 0) {
            int value = (int)unit->keep_alive_interval_sec;
            if (setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &value, sizeof(value)) != 0) {
                return fail(err, cap, "TCP_KEEPINTVL", addr);
            }
        }
        if (unit->keep_alive_count != 0) {
            int value = (int)unit->keep_alive_count;
            if (setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &value, sizeof(value)) != 0) {
                return fail(err, cap, "TCP_KEEPCNT", addr);
            }
        }
    }
    if (unit->defer_accept_set && type == SOCK_STREAM && inet_family(family)) {
        int value = (int)unit->defer_accept_sec;
        if (setsockopt(fd, IPPROTO_TCP, TCP_DEFER_ACCEPT, &value, sizeof(value)) != 0) {
            return fail(err, cap, "TCP_DEFER_ACCEPT", addr);
        }
    }
    return NX_OK;
}
