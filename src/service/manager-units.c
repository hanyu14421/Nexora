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


static bool prepared_name_valid(const char *name, bool *is_target)
{
    size_t n = name == NULL ? 0 : strlen(name);
    bool socket = n > 7 && strcmp(name + n - 7, ".socket") == 0;
    bool timer = n > 6 && strcmp(name + n - 6, ".timer") == 0;
    bool target = n > 7 && strcmp(name + n - 7, ".target") == 0;

    if (is_target != NULL) {
        *is_target = target;
    }
    return socket || timer || target;
}

nx_error nx_manager_register_prepared_templates(nx_manager *mgr,
                                                const nx_unit *templates, size_t count,
                                                nx_unit_diag *diag)
{
    nx_unit units[NX_UNIT_MAX];
    size_t old_count;
    size_t i;
    size_t j;
    nx_error err;

    if (mgr == NULL || (count > 0 && templates == NULL) || count > NX_UNIT_MAX) {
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
        const nx_unit *tpl = &templates[i];
        bool is_target = false;
        nx_service *svc;
        nx_unit unit;

        if (tpl->name[0] == '\0' || !prepared_name_valid(tpl->name, &is_target) ||
            !nx_unit_stem_valid(tpl->name)) {
            if (diag != NULL) {
                diag->line = 0;
                (void)snprintf(diag->message, sizeof(diag->message),
                               "invalid prepared unit name '%s' (expected *.socket, *.timer "
                               "or *.target)",
                               tpl->name);
            }
            mgr->count = old_count;
            return NX_ERR_PARSE;
        }
        if (nx_mgr_find_service(mgr, tpl->name) != NULL) {
            if (diag != NULL) {
                diag->line = 0;
                (void)snprintf(diag->message, sizeof(diag->message),
                               "prepared unit '%s' collides with a loaded service or duplicate",
                               tpl->name);
            }
            mgr->count = old_count;
            return NX_ERR_CONFLICT;
        }
        svc = &mgr->services[mgr->count];
        memset(svc, 0, sizeof(*svc));
        nx_unit_init(&unit);
        (void)snprintf(unit.name, sizeof(unit.name), "%s", tpl->name);
        if (tpl->description[0] != '\0') {
            (void)snprintf(unit.description, sizeof(unit.description), "%s", tpl->description);
        } else {
            (void)snprintf(unit.description, sizeof(unit.description), "prepared %s",
                           is_target ? "target unit" : "activation unit");
        }
        unit.kind = is_target ? NX_UNIT_KIND_GROUP : NX_UNIT_KIND_INTERNAL;
        unit.ready = NX_UNIT_READY_IMMEDIATE;
        unit.requires_count = tpl->requires_count;
        unit.wants_count = tpl->wants_count;
        unit.after_count = tpl->after_count;
        unit.before_count = tpl->before_count;
        unit.conflicts_count = tpl->conflicts_count;
        for (j = 0; j < tpl->requires_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(unit.requires[j], NX_UNIT_NAME_MAX, "%s", tpl->requires[j]);
        }
        for (j = 0; j < tpl->wants_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(unit.wants[j], NX_UNIT_NAME_MAX, "%s", tpl->wants[j]);
        }
        for (j = 0; j < tpl->after_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(unit.after[j], NX_UNIT_NAME_MAX, "%s", tpl->after[j]);
        }
        for (j = 0; j < tpl->before_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(unit.before[j], NX_UNIT_NAME_MAX, "%s", tpl->before[j]);
        }
        for (j = 0; j < tpl->conflicts_count && j < NX_UNIT_DEPS_MAX; j++) {
            (void)snprintf(unit.conflicts[j], NX_UNIT_NAME_MAX, "%s", tpl->conflicts[j]);
        }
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

nx_error nx_manager_register_prepared_units(nx_manager *mgr, const char *const *names,
                                            size_t count, nx_unit_diag *diag)
{
    nx_unit templates[NX_UNIT_MAX];
    size_t i;
    nx_error err;

    if (mgr == NULL || (count > 0 && names == NULL) || count > NX_UNIT_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < count; i++) {
        nx_unit_init(&templates[i]);
        if (names[i] == NULL || strlen(names[i]) >= sizeof(templates[i].name)) {
            if (diag != NULL) {
                diag->line = 0;
                (void)snprintf(diag->message, sizeof(diag->message),
                               "invalid prepared unit name");
            }
            return NX_ERR_PARSE;
        }
        (void)snprintf(templates[i].name, sizeof(templates[i].name), "%s", names[i]);
    }
    err = nx_manager_register_prepared_templates(mgr, templates, count, diag);
    return err;
}
