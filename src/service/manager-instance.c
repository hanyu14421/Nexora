#define _POSIX_C_SOURCE 200809L

#define NX_GROUP_KILL_MAX_ATTEMPTS 3u

#include "manager_internal.h"

#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void instance_set_error(nx_manager *mgr, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

static void instance_set_error(nx_manager *mgr, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(mgr->last_error, sizeof(mgr->last_error), fmt, args);
    va_end(args);
}

size_t nx_manager_instance_count(const nx_manager *mgr)
{
    size_t i;
    size_t count = 0;
    if (mgr == NULL) {
        return 0;
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        if (mgr->instances[i].active) {
            count++;
        }
    }
    return count;
}

size_t nx_manager_instance_count_service(const nx_manager *mgr, const char *service)
{
    size_t i;
    size_t count = 0;
    if (mgr == NULL || service == NULL) {
        return 0;
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        if (mgr->instances[i].active && strcmp(mgr->instances[i].service, service) == 0) {
            count++;
        }
    }
    return count;
}

nx_service_state nx_manager_instance_state(const nx_manager *mgr, const char *name)
{
    size_t i;
    if (mgr == NULL || name == NULL) {
        return NX_SERVICE_FAILED;
    }
    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        if (mgr->instances[i].active && strcmp(mgr->instances[i].name, name) == 0) {
            return nx_lifecycle_state(&mgr->instances[i].life);
        }
    }
    return NX_SERVICE_FAILED;
}

bool nx_manager_instance_name(const nx_manager *mgr, size_t index, char *out, size_t cap)
{
    if (mgr == NULL || out == NULL || cap == 0 || index >= NX_INSTANCE_MAX ||
        !mgr->instances[index].active) {
        return false;
    }
    (void)snprintf(out, cap, "%s", mgr->instances[index].name);
    return true;
}

static void replace_all(char *text, size_t cap, const char *needle, const char *value)
{
    char tmp[NX_UNIT_CMD_MAX];
    size_t needle_len = strlen(needle);
    size_t value_len = strlen(value);
    const char *p = text;
    size_t used = 0;

    if (needle_len == 0) {
        return;
    }
    while (*p != '\0') {
        const char *hit = strstr(p, needle);
        size_t chunk;
        if (hit == NULL) {
            chunk = strlen(p);
            if (used + chunk >= cap) {
                chunk = cap - used - 1;
            }
            memcpy(tmp + used, p, chunk);
            used += chunk;
            break;
        }
        chunk = (size_t)(hit - p);
        if (used + chunk + value_len >= cap) {
            chunk = cap - used - 1;
            if (chunk > (size_t)(hit - p)) {
                chunk = (size_t)(hit - p);
            }
        }
        memcpy(tmp + used, p, chunk);
        used += chunk;
        if (used + value_len < cap) {
            memcpy(tmp + used, value, value_len);
            used += value_len;
        }
        p = hit + needle_len;
    }
    tmp[used] = '\0';
    (void)snprintf(text, cap, "%s", tmp);
}

static void expand_template(nx_unit *unit, const char *id)
{
    replace_all(unit->exec_start, sizeof(unit->exec_start), "%i", id);
    replace_all(unit->exec_start, sizeof(unit->exec_start), "%I", id);
    if (unit->has_exec_stop) {
        replace_all(unit->exec_stop, sizeof(unit->exec_stop), "%i", id);
        replace_all(unit->exec_stop, sizeof(unit->exec_stop), "%I", id);
    }
}

static int open_instance_log(const nx_instance *inst)
{
    int fd;
    if (inst->log_path[0] == '\0') {
        return -1;
    }
    fd = open(inst->log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0640);
    return fd;
}

static nx_error spawn_instance(nx_manager *mgr, nx_instance *inst)
{
    nx_fd_plan plan = nx_fd_plan_from_packet(&inst->connection);
    int log_fd;
    int child_stdout = -1;
    int child_stderr = -1;
    bool capture;
    nx_error err;

    if (!nx_mgr_set_instance_state(mgr, inst, NX_SERVICE_STARTING, "connection starting")) {
        instance_set_error(mgr, "connection lifecycle is not startable for '%s'", inst->name);
        return NX_ERR_INTERNAL;
    }
    (void)nx_output_drain(mgr, &inst->output, "instance", inst->name, 0);
    nx_output_close(&inst->output);
    log_fd = open_instance_log(inst);
    if (log_fd >= 0 && log_fd < 10) {
        int high = fcntl(log_fd, F_DUPFD, 10);
        if (high >= 0) {
            close(log_fd);
            log_fd = high;
        }
    }
    if (inst->log_path[0] != '\0' && log_fd < 0) {
        (void)nx_mgr_set_instance_state(mgr, inst, NX_SERVICE_FAILED,
                                       "handler log open failed");
        instance_set_error(mgr, "cannot open handler log for '%s'", inst->name);
        return NX_ERR_IO;
    }
    capture = nx_output_enabled(mgr);
    if (capture && nx_output_open(&inst->output, log_fd, &child_stdout, &child_stderr,
                                  -1) == NX_OK) {
        log_fd = -1; /* the output reader owns the raw mirror descriptor */
    } else if (capture) {
        capture = false;
        log_fd = open_instance_log(inst); /* pipes unavailable: legacy direct file */
    }
    {
        nx_proc_spawn_options options;
        nx_mgr_exec_options(&inst->unit, &options);
        if (capture) {
            err = nx_proc_spawn_plan_streams(inst->unit.exec_start, &inst->proc,
                                             inst->unit.timeout_start_sec * 1000u, &plan,
                                             child_stdout, child_stderr,
                                             inst->unit.run_in_cgroup, &options);
        } else {
            err = nx_proc_spawn_plan_options(inst->unit.exec_start, &inst->proc,
                                             inst->unit.timeout_start_sec * 1000u, &plan,
                                             log_fd, inst->unit.run_in_cgroup, &options);
        }
    }
    if (child_stdout >= 0) {
        close(child_stdout);
    }
    if (child_stderr >= 0) {
        close(child_stderr);
    }
    if (!capture && log_fd >= 0) {
        close(log_fd);
    }
    if (err != NX_OK) {
        nx_output_close(&inst->output);
        (void)nx_mgr_set_instance_state(mgr, inst, NX_SERVICE_FAILED,
                                       "connection spawn failed");
        instance_set_error(mgr, "connection spawn failed for '%s'", inst->name);
        return err;
    }
    inst->output.pid = inst->proc.pid;
    inst->has_proc = true;
    inst->group_kill_sent = false;
    (void)nx_mgr_set_instance_state(mgr, inst, NX_SERVICE_RUNNING, "running");
    inst->started_ms = nx_mgr_now_ms();
    return NX_OK;
}

static bool instance_required_restart_pending(nx_manager *mgr, const nx_instance *inst,
                                              char *name, size_t cap)
{
    size_t i;
    for (i = 0; i < inst->unit.requires_count; i++) {
        const char *req = (const char *)inst->unit.requires + i * NX_UNIT_NAME_MAX;
        nx_service *dep = nx_mgr_find_service(mgr, req);
        if (dep != NULL && nx_lifecycle_state(&dep->life) == NX_SERVICE_FAILED &&
            dep->restart_pending) {
            (void)snprintf(name, cap, "%s", req);
            return true;
        }
    }
    return false;
}

static bool instance_required_failed(nx_manager *mgr, const nx_instance *inst,
                                     char *name, size_t cap)
{
    size_t i;
    for (i = 0; i < inst->unit.requires_count; i++) {
        const char *req = (const char *)inst->unit.requires + i * NX_UNIT_NAME_MAX;
        nx_service *dep = nx_mgr_find_service(mgr, req);
        if (dep != NULL && nx_lifecycle_state(&dep->life) == NX_SERVICE_FAILED) {
            (void)snprintf(name, cap, "%s", req);
            return true;
        }
    }
    return false;
}

static nx_error restart_instance(nx_manager *mgr, nx_instance *inst, uint64_t now)
{
    char waiting[NX_UNIT_NAME_MAX];
    nx_error err;

    if (instance_required_restart_pending(mgr, inst, waiting, sizeof(waiting))) {
        inst->restart_pending = true;
        inst->restart_at_ms = now + 500u;
        (void)nx_lifecycle_transition(&inst->life, NX_SERVICE_FAILED, now,
                                      "connection restart waiting for required service");
        instance_set_error(mgr, "connection restart waiting for '%s'", waiting);
        return NX_OK;
    }
    if (instance_required_failed(mgr, inst, waiting, sizeof(waiting))) {
        instance_set_error(mgr, "connection required service '%s' is failed", waiting);
        return NX_ERR_IO;
    }
    err = nx_mgr_start_dependency_closure_for(mgr, &inst->unit, inst);
    if (err != NX_OK) {
        instance_set_error(mgr, "connection dependency plan failed for '%s'", inst->name);
        return err;
    }
    return spawn_instance(mgr, inst);
}

nx_error nx_mgr_start_connection_packet(nx_manager *mgr, nx_activation_packet *packet)
{
    nx_service *base = NULL;
    nx_instance *slot = NULL;
    nx_unit template_unit;
    char lookup[NX_UNIT_NAME_MAX];
    char instance_id[32];
    char instance_name[128];
    nx_error err;
    unsigned limit;

    if (mgr == NULL || packet == NULL || packet->kind != NX_ACTIVATION_CONNECTION ||
        packet->fd_count != 1 || packet->fds[0] < 0) {
        nx_activation_packet_close(packet);
        return NX_ERR_INVALID_ARGUMENT;
    }
    limit = packet->max_handlers == 0 ? NX_INSTANCE_MAX : packet->max_handlers;
    if (limit > NX_INSTANCE_MAX) {
        limit = NX_INSTANCE_MAX;
    }
    (void)snprintf(lookup, sizeof(lookup), "%s", packet->service);
    if (strlen(lookup) > 8 && strcmp(lookup + strlen(lookup) - 8, ".service") == 0) {
        lookup[strlen(lookup) - 8] = '\0';
    }
    base = nx_mgr_find_service(mgr, lookup);
    if (base == NULL) {
        char *at = strchr(lookup, '@');
        if (at != NULL) {
            char base_name[NX_UNIT_NAME_MAX];
            size_t n = (size_t)(at - lookup) + 1;
            if (n >= sizeof(base_name)) {
                nx_activation_packet_close(packet);
                instance_set_error(mgr, "template name too long for '%s'", packet->service);
                return NX_ERR_INVALID_ARGUMENT;
            }
            memcpy(base_name, lookup, n);
            base_name[n] = '\0';
            base = nx_mgr_find_service(mgr, base_name);
        }
    }
    if (base == NULL) {
        nx_activation_packet_close(packet);
        instance_set_error(mgr, "connection handler refers to unknown service '%s'",
                           packet->service);
        return NX_ERR_NOT_FOUND;
    }
    {
        int reason = nx_mgr_connection_limit_reason(mgr, base->unit.name, packet, limit);

        if (reason != 0) {
            nx_activation_packet_close(packet);
            instance_set_error(mgr, reason == 2
                                       ? "per-source connection limit reached for '%s'"
                                       : "connection limit reached for '%s'",
                               packet->service);
            return NX_ERR_CONFLICT;
        }
    }
    slot = nx_mgr_free_instance_slot(mgr);
    if (slot == NULL) {
        nx_activation_packet_close(packet);
        instance_set_error(mgr, "no free connection handler slot for '%s'", packet->service);
        return NX_ERR_CONFLICT;
    }
    memset(slot, 0, sizeof(*slot));
    nx_output_init(&slot->output);
    slot->connection.fd_count = 0;
    slot->owner = mgr;
    mgr->instance_seq++;
    (void)snprintf(instance_id, sizeof(instance_id), "%u", mgr->instance_seq);
    template_unit = base->unit;
    if (strchr(base->unit.name, '@') != NULL) {
        (void)snprintf(instance_name, sizeof(instance_name), "%.29s%.9s.service",
                       base->unit.name, instance_id);
        (void)snprintf(template_unit.name, sizeof(template_unit.name), "%.29s%.9s.service",
                       base->unit.name, instance_id);
        expand_template(&template_unit, instance_id);
    } else {
        (void)snprintf(instance_name, sizeof(instance_name), "%s", base->unit.name);
    }
    err = nx_mgr_start_dependency_closure_for(mgr, &template_unit, slot);
    if (err != NX_OK) {
        nx_activation_packet_close(packet);
        memset(slot, 0, sizeof(*slot));
        nx_output_init(&slot->output);
        slot->connection.fd_count = 0;
        return err;
    }
    slot->active = true;
    nx_lifecycle_init(&slot->life, NX_SERVICE_STOPPED, nx_mgr_now_ms(), "connection allocated");
    slot->connection = *packet;
    slot->last_exit_code = -1;
    slot->restart_window_start_ms = nx_mgr_now_ms();
    (void)snprintf(slot->name, sizeof(slot->name), "%s", instance_name);
    (void)snprintf(slot->service, sizeof(slot->service), "%s", base->unit.name);
    (void)snprintf(slot->instance_id, sizeof(slot->instance_id), "%s", instance_id);
    slot->unit = template_unit;
    if (packet->log_dir[0] != '\0') {
        (void)snprintf(slot->log_path, sizeof(slot->log_path), "%.200s/%.120s.log",
                       packet->log_dir, instance_name);
    }
    err = spawn_instance(mgr, slot);
    if (err != NX_OK) {
        nx_mgr_close_instance(mgr, slot);
        memset(slot, 0, sizeof(*slot));
        nx_output_init(&slot->output);
        slot->connection.fd_count = 0;
        return err;
    }
    mgr->instance_count = nx_manager_instance_count(mgr);
    return NX_OK;
}

static void finish_instance_exit(nx_manager *mgr, nx_instance *inst, uint64_t now)
{
    nx_proc_group_quiescence quiescence = nx_proc_group_state(&inst->proc);

    nx_proc_reap(&inst->proc);
    if (!inst->proc.reaped) {
        instance_set_error(mgr, "connection reap failed for '%s'; retaining resources",
                           inst->name);
        return;
    }
    if (inst->proc.containment != NULL) {
        instance_set_error(mgr, "connection containment cleanup failed for '%s'; retaining "
                           "resources", inst->name);
        return;
    }
    inst->last_exit_code = inst->proc.code;
    inst->last_signal = inst->proc.signaled ? inst->proc.signal : 0;
    inst->has_proc = false;
    inst->group_kill_sent = false;

    if (nx_lifecycle_state(&inst->life) == NX_SERVICE_STOPPING) {
        (void)nx_lifecycle_transition(
            &inst->life, NX_SERVICE_STOPPED, now,
            quiescence == NX_PROC_GROUP_EMPTY_BEST_EFFORT
                ? "connection stopped (best-effort group quiescence; no cgroup)"
                : "connection stopped");
        nx_mgr_close_instance(mgr, inst);
        return;
    }
    {
        bool restart_requested = nx_mgr_restart_policy_matches(
            &inst->unit, inst->last_exit_code, inst->last_signal);
        if (restart_requested &&
            nx_mgr_restart_budget_take(&inst->unit, &inst->restart_count,
                                       &inst->restart_window_start_ms, now)) {
            inst->restart_pending = true;
            inst->restart_at_ms = now + (uint64_t)inst->unit.restart_sec * 1000ULL;
            if (!nx_mgr_set_instance_state_from(mgr, inst, NX_SERVICE_FAILED, now,
                                           "connection exited, restart pending")) {
                nx_lifecycle_note(&inst->life, "connection exited, restart pending");
            }
            return;
        }
        if (restart_requested) {
            instance_set_error(mgr, "connection start limit reached for '%s'", inst->name);
        }
    }
    {
        nx_service_state terminal = inst->last_signal != 0 || inst->last_exit_code != 0
                                        ? NX_SERVICE_FAILED : NX_SERVICE_STOPPED;
        if (!nx_mgr_set_instance_state_from(mgr, inst, terminal, now,
                                       terminal == NX_SERVICE_FAILED
                                           ? "connection failed" : "connection exited")) {
            nx_lifecycle_note(&inst->life, terminal == NX_SERVICE_FAILED
                                             ? "connection failed" : "connection exited");
        }
    }
    nx_mgr_close_instance(mgr, inst);
}

unsigned nx_mgr_poll_instances(nx_manager *mgr)
{
    unsigned changed = 0;
    uint64_t now = nx_mgr_now_ms();
    size_t i;

    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        nx_instance *inst = &mgr->instances[i];
        if (!inst->active) {
            continue;
        }
        if (inst->output_closing) {
            nx_mgr_close_instance(mgr, inst);
            changed++;
            continue;
        }
        if (inst->has_proc) {
            bool leader_exited = inst->proc.exited;
            if (!leader_exited && inst->proc.active && nx_proc_poll(&inst->proc)) {
                leader_exited = true;
                changed++;
            }
            if (leader_exited) {
                if (nx_proc_group_alive(&inst->proc)) {
                    if (!inst->group_kill_sent) {
                        bool transitioned = false;
                        nx_error kill_err;
                        if (nx_lifecycle_state(&inst->life) == NX_SERVICE_RUNNING) {
                            transitioned = nx_lifecycle_transition(
                                &inst->life, NX_SERVICE_FAILED, now,
                                "leader exited, group still alive");
                            if (!transitioned) {
                                nx_lifecycle_note(&inst->life,
                                                  "leader exited, group still alive");
                            }
                        } else {
                            nx_lifecycle_note(&inst->life, "leader exited, group still alive");
                        }
                        kill_err = nx_mgr_kill_process_group(&inst->proc);
                        if (kill_err == NX_OK) {
                            inst->group_kill_sent = true;
                            inst->proc.group_kill_attempts = 0;
                            changed++;
                        } else if (inst->proc.identity_lost) {
                            instance_set_error(mgr, "process-group identity lost for '%s'; "
                                                     "group still alive", inst->name);
                            nx_lifecycle_note(&inst->life, "leader reaped externally; group "
                                                           "still alive; identity lost; "
                                                           "not signaling");
                            if (transitioned) {
                                changed++;
                            }
                        } else if (++inst->proc.group_kill_attempts >=
                                   NX_GROUP_KILL_MAX_ATTEMPTS) {
                            inst->group_kill_sent = true;
                            instance_set_error(mgr, "SIGKILL failed for '%s' after %u "
                                                     "attempts; awaiting quiescence",
                                               inst->name, NX_GROUP_KILL_MAX_ATTEMPTS);
                            nx_lifecycle_note(&inst->life, "SIGKILL retry budget exhausted; "
                                                           "group still alive; awaiting quiescence");
                            if (transitioned) {
                                changed++;
                            }
                        } else {
                            instance_set_error(mgr, "SIGKILL failed for '%s' (attempt %u/%u); "
                                                     "will retry", inst->name,
                                               inst->proc.group_kill_attempts,
                                               NX_GROUP_KILL_MAX_ATTEMPTS);
                            nx_lifecycle_note(&inst->life, "leader exited, group still alive; "
                                                           "SIGKILL failed; will retry");
                            if (transitioned) {
                                changed++;
                            }
                        }
                    }
                    continue;
                }
                finish_instance_exit(mgr, inst, now);
                changed++;
                continue;
            }
        }
        if (inst->restart_pending && now >= inst->restart_at_ms) {
            inst->restart_pending = false;
            if (restart_instance(mgr, inst, now) != NX_OK) {
                nx_mgr_close_instance(mgr, inst);
                changed++;
            } else if (inst->restart_pending) {
                changed++;
            } else {
                changed++;
            }
        }
    }
    mgr->instance_count = nx_manager_instance_count(mgr);
    return changed;
}

nx_error nx_mgr_stop_instances(nx_manager *mgr)
{
    size_t i;
    nx_error err = NX_OK;

    for (i = 0; i < NX_INSTANCE_MAX; i++) {
        nx_instance *inst = &mgr->instances[i];
        uint64_t deadline;
        if (!inst->active) {
            continue;
        }
        inst->restart_pending = false;
        if (nx_lifecycle_state(&inst->life) == NX_SERVICE_STOPPED) {
            nx_mgr_close_instance(mgr, inst);
            continue;
        }
        if (nx_lifecycle_state(&inst->life) != NX_SERVICE_STOPPING &&
            !nx_mgr_set_instance_state(mgr, inst, NX_SERVICE_STOPPING,
                                       "connection stopping")) {
            nx_mgr_close_instance(mgr, inst);
            continue;
        }
        deadline = nx_mgr_now_ms() + (uint64_t)inst->unit.timeout_stop_sec * 1000ULL;
        if (inst->has_proc) {
            nx_stop_result result = nx_mgr_stop_process(&inst->proc, &inst->has_proc,
                                                        deadline, NULL);
            if (result == NX_STOP_STILL_ALIVE) {
                instance_set_error(mgr, "connection stop timeout, group still alive for '%s'",
                                   inst->name);
                err = NX_ERR_IO;
                continue;
            }
            if (result == NX_STOP_EXITED) {
                inst->last_exit_code = inst->proc.code;
                inst->last_signal = inst->proc.signaled ? inst->proc.signal : 0;
                nx_proc_reap(&inst->proc);
                if (!inst->proc.reaped || inst->proc.containment != NULL) {
                    instance_set_error(mgr, "connection reap failed for '%s'; retaining "
                                           "resources", inst->name);
                    err = NX_ERR_IO;
                    continue;
                }
            }
        }
        (void)nx_mgr_set_instance_state(mgr, inst, NX_SERVICE_STOPPED,
                                        "connection stopped");
        nx_mgr_close_instance(mgr, inst);
    }
    mgr->instance_count = nx_manager_instance_count(mgr);
    return err;
}
