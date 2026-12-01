#ifndef NEXORA_SOCKET_CONFIG_INTERNAL_H
#define NEXORA_SOCKET_CONFIG_INTERNAL_H

#include "nexora/activation/socket.h"

nx_error nx_socket_config_add_endpoint(nx_socket_unit *unit, nx_socket_source source,
                                       nx_socket_kind kind, const char *address,
                                       const char *provider, const char *provider_id,
                                       int line, nx_unit_diag *diag);
nx_error nx_socket_config_add_netlink(nx_socket_unit *unit, const char *value, int line,
                                      nx_unit_diag *diag);
bool has_socket_endpoint(const nx_socket_unit *unit);
bool has_unix_path_endpoint(const nx_socket_unit *unit);
bool has_unix_stream_endpoint(const nx_socket_unit *unit);
int nx_socket_config_add_symlinks(nx_socket_unit *unit, const char *value, int line,
                                  nx_unit_diag *diag);
int nx_socket_config_parse_option(nx_socket_unit *unit, const char *key, const char *value,
                                  int line, nx_unit_diag *diag);
nx_error nx_socket_config_add_exec(nx_socket_unit *unit, nx_socket_exec_phase phase,
                                   const char *value, int line, nx_unit_diag *diag);

nx_error nx_socket_parse_unit_directive(nx_socket_unit *unit, const char *key,
                                        const char *value, int line, bool *described,
                                        nx_unit_diag *diag);

#endif
