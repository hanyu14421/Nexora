#ifndef NEXORA_CONFIG_UNIT_INTERNAL_H
#define NEXORA_CONFIG_UNIT_INTERNAL_H

#include <stdbool.h>

#include "nexora/config/unit.h"

typedef struct {
    bool description;
    bool type;
    bool kind;
    bool ready;
    bool exec_start;
    bool exec_stop;
    bool exec_reload;
    bool run_in_cgroup;
    bool working_directory;
    bool umask;
    bool restart;
    bool restart_sec;
    bool timeout_start_sec;
    bool timeout_stop_sec;
    bool start_limit_burst;
    bool start_limit_interval_sec;
} seen_flags;

nx_error nx_unit_handle_service_key(const char *key, const char *value, int line, nx_unit *unit,
                                    seen_flags *seen, nx_unit_diag *diag);
nx_error nx_unit_handle_lifecycle_key(const char *key, const char *value, int line, nx_unit *unit,
                                      seen_flags *seen, nx_unit_diag *diag);

#endif
