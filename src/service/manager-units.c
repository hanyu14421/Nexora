#define _POSIX_C_SOURCE 200809L

#include "nexora/service/manager.h"
#include "nexora/config/unit_syntax.h"

#include <stdio.h>
#include <string.h>

#include "manager_internal.h"

size_t nx_manager_service_count(const nx_manager *mgr)
{
    size_t i;
    size_t count = 0;

    if (mgr == NULL) {
        return 0;
    }
    for (i = 0; i < mgr->count; i++) {
        if (!mgr->services[i].prepared) {
            count++;
        }
    }
    return count;
}

bool nx_manager_owns_pid(const nx_manager *mgr, pid_t pid)
{
    size_t i;

    if (mgr == NULL || pid <= 0) {
        return false;
    }
    for (i = 0; i < mgr->count; i++) {
        const nx_service *svc = &mgr->services[i];

        if (svc->has_proc && svc->proc.pid == pid) {
            return true;
        }
        if (svc->exec_stop_active && svc->exec_stop.pid == pid) {
            return true;
        }
        if (svc->reload_active && svc->reload.pid == pid) {
            return true;
        }
    }
    for (i = 0; i < mgr->instance_count; i++) {
        const nx_instance *instance = &mgr->instances[i];

        if (instance->has_proc && instance->proc.pid == pid) {
            return true;
        }
    }
    return false;
}


nx_error nx_manager_register_prepared_units(nx_manager *mgr, const char *const *names,
                                            size_t count, nx_unit_diag *diag)
{
    nx_unit units[NX_UNIT_MAX];
    size_t old_count;
    size_t i;
    nx_error err;

    if (mgr == NULL || (count > 0 && names == NULL) || count > NX_UNIT_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (count > NX_UNIT_MAX - mgr->count) {
        if (diag != NULL) {
            diag->line = 0;
            (void)snprintf(diag->message, sizeof(diag->message),
                           "prepared unit registration exceeds NX_UNIT_MAX");
        }
        return NX_ERR_CONFLICT;
    }
    old_count = mgr->count;
    for (i = 0; i < count; i++) {
        const char *name = names[i];
        size_t n = name == NULL ? 0 : strlen(name);
        bool is_socket = n > 7 && strcmp(name + n - 7, ".socket") == 0;
        bool is_timer = n > 6 && strcmp(name + n - 6, ".timer") == 0;
        nx_service *svc;
        nx_unit unit;

        if (name == NULL || !(is_socket || is_timer) || !nx_unit_stem_valid(name)) {
            if (diag != NULL) {
                diag->line = 0;
                (void)snprintf(diag->message, sizeof(diag->message),
                               "invalid prepared unit name '%s' (expected *.socket or *.timer)",
                               name == NULL ? "" : name);
            }
            mgr->count = old_count;
            return NX_ERR_PARSE;
        }
        if (nx_mgr_find_service(mgr, name) != NULL) {
            if (diag != NULL) {
                diag->line = 0;
                (void)snprintf(diag->message, sizeof(diag->message),
                               "prepared unit '%s' collides with a loaded service", name);
            }
            mgr->count = old_count;
            return NX_ERR_CONFLICT;
        }
        svc = &mgr->services[mgr->count];
        memset(svc, 0, sizeof(*svc));
        nx_unit_init(&unit);
        (void)snprintf(unit.name, sizeof(unit.name), "%s", name);
        (void)snprintf(unit.description, sizeof(unit.description), "prepared %s",
                       is_socket ? "socket activation unit" : "timer unit");
        unit.kind = NX_UNIT_KIND_INTERNAL;
        unit.ready = NX_UNIT_READY_IMMEDIATE;
        svc->unit = unit;
        svc->owner = mgr;
        svc->last_exit_code = -1;
        svc->prepared = true;
        nx_output_init(&svc->output);
        nx_proc_init(&svc->exec_stop);
        nx_lifecycle_init(&svc->life, NX_SERVICE_STOPPED, nx_mgr_now_ms(), "prepared");
        mgr->count++;
    }
    for (i = 0; i < mgr->count; i++) {
        units[i] = mgr->services[i].unit;
    }
    err = nx_service_graph_build(&mgr->graph, units, mgr->count, diag);
    if (err != NX_OK) {
        mgr->count = old_count;
        return err;
    }
    return NX_OK;
}

