#define _POSIX_C_SOURCE 200809L

#include "manager_internal.h"

#include <signal.h>
#include <stdio.h>
#include <stdatomic.h>

const char *nx_service_phase_name(nx_service_phase phase)
{
    switch (phase) {
    case NX_PHASE_INACTIVE: return "inactive";
    case NX_PHASE_ACTIVATING: return "activating";
    case NX_PHASE_ACTIVE: return "active";
    case NX_PHASE_DEACTIVATING: return "deactivating";
    case NX_PHASE_RELOADING: return "reloading";
    case NX_PHASE_CLEANUP: return "cleanup";
    case NX_PHASE_FAILED: return "failed";
    default: return "unknown";
    }
}

nx_service_phase nx_service_phase_of(const nx_service *svc)
{
    if (svc == NULL) {
        return NX_PHASE_FAILED;
    }
    /* Terminal/transitional main states win over the operation phase. Only a
     * healthy RUNNING service can be described as reloading. */
    switch (nx_lifecycle_state(&svc->life)) {
    case NX_SERVICE_STOPPED:
        return svc->restart_pending ? NX_PHASE_ACTIVATING : NX_PHASE_INACTIVE;
    case NX_SERVICE_STARTING:
        return NX_PHASE_ACTIVATING;
    case NX_SERVICE_RUNNING:
        return svc->reload_active ? NX_PHASE_RELOADING : NX_PHASE_ACTIVE;
    case NX_SERVICE_STOPPING:
        if (svc->exec_stop_active ||
            (svc->proc.reaped && svc->proc.containment != NULL) ||
            (svc->reload.reaped && svc->reload.containment != NULL)) {
            return NX_PHASE_CLEANUP;
        }
        return NX_PHASE_DEACTIVATING;
    case NX_SERVICE_FAILED:
        return svc->restart_pending ? NX_PHASE_ACTIVATING : NX_PHASE_FAILED;
    default:
        return NX_PHASE_FAILED;
    }
}

nx_service_phase nx_manager_phase(const nx_manager *mgr, const char *name)
{
    return nx_service_phase_of(nx_manager_find_const(mgr, name));
}

static _Atomic(nx_mgr_reload_reap_hook) reload_reap_hook;

void nx_mgr_set_reload_reap_hook(nx_mgr_reload_reap_hook hook)
{
    atomic_store(&reload_reap_hook, hook);
}

static bool reload_reap(nx_service *svc)
{
    nx_mgr_reload_reap_hook hook = atomic_load(&reload_reap_hook);

    if (hook != NULL) {
        return hook();
    }
    nx_proc_reap(&svc->reload);
    return svc->reload.reaped;
}

bool nx_mgr_reload_abort(nx_service *svc)
{
    bool has_helper;
    nx_stop_result result;
    uint64_t deadline;

    if (svc == NULL || !svc->reload_active) {
        return true;
    }
    if (!svc->reload.active && !svc->reload.exited &&
        svc->reload.containment == NULL) {
        svc->reload_active = false;
        return true;
    }
    has_helper = svc->reload.active || svc->reload.exited || svc->reload.containment != NULL;
    deadline = nx_mgr_now_ms() + 2000u;
    result = nx_mgr_stop_process(&svc->reload, &has_helper, deadline, NULL);
    if (result == NX_STOP_STILL_ALIVE) {
        nx_mgr_set_reason(svc, "ExecReload cleanup failed; retaining supervision");
        return false;
    }
    if (result == NX_STOP_EXITED && !reload_reap(svc)) {
        nx_mgr_set_reason(svc, "ExecReload reap failed; retaining supervision");
        return false;
    }
    if (!svc->reload.reaped) {
        nx_mgr_set_reason(svc, "ExecReload reap failed; retaining supervision");
        return false;
    }
    if (svc->reload.containment == NULL) {
        svc->reload_active = false;
        return true;
    }
    nx_mgr_set_reason(svc, "ExecReload containment cleanup failed; retaining supervision");
    return false;
}

bool nx_mgr_reload_step(nx_service *svc)
{
    nx_proc *helper = &svc->reload;
    uint64_t now = nx_mgr_now_ms();

    if (!svc->reload_active) {
        return false;
    }
    if (helper->active) {
        (void)nx_proc_poll(helper);
    }
    if (nx_proc_group_alive(helper)) {
        if (now < svc->reload_deadline_ms) {
            return false;
        }
        if (!svc->reload_kill_sent) {
            nx_error err = nx_proc_signal(helper, SIGKILL);
            if (err != NX_OK) {
                nx_mgr_set_reason(svc, "ExecReload SIGKILL failed; will retry");
                return false;
            }
            svc->reload_kill_sent = true;
            svc->reload_deadline_ms = now + 2000u;
            if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
                nx_mgr_set_reason(svc, "ExecReload timeout, SIGKILL sent");
            }
            return true;
        }
        if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
            nx_mgr_set_reason(svc, "ExecReload cleanup failed; retaining supervision");
        }
        return false;
    }
    if (!reload_reap(svc)) {
        if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
            nx_mgr_set_reason(svc, "ExecReload reap failed; retaining supervision");
        }
        return false;
    }
    if (!helper->reaped) {
        if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
            nx_mgr_set_reason(svc, "ExecReload reap failed; retaining supervision");
        }
        return false;
    }
    if (helper->containment != NULL) {
        if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
            nx_mgr_set_reason(svc, "ExecReload containment cleanup failed; retaining supervision");
        }
        return false;
    }
    svc->reload_active = false;
    /* Never overwrite the reason of a concurrent main-service failure. */
    if (nx_lifecycle_state(&svc->life) == NX_SERVICE_RUNNING) {
        if (helper->signaled || helper->code != 0) {
            nx_mgr_set_reason(svc, "reload helper failed; service remains running");
        } else {
            nx_mgr_set_reason(svc, "reload completed");
        }
    }
    return true;
}

nx_error nx_manager_reload(nx_manager *mgr, const char *name)
{
    nx_service *svc = mgr == NULL ? NULL : nx_manager_find(mgr, name);
    nx_error err = NX_OK;

    if (mgr == NULL) {
        err = NX_ERR_INVALID_ARGUMENT;
    } else if (svc == NULL) {
        (void)snprintf(mgr->last_error, sizeof(mgr->last_error), "unknown unit '%s'", name);
        err = NX_ERR_NOT_FOUND;
    } else if (nx_lifecycle_state(&svc->life) != NX_SERVICE_RUNNING || !svc->has_proc) {
        err = NX_ERR_CONFLICT;
    } else if (!svc->unit.has_exec_reload) {
        nx_mgr_set_reason(svc, "reload requested but ExecReload is not configured");
        err = NX_ERR_UNSUPPORTED;
    } else if (svc->reload_active) {
        err = NX_ERR_CONFLICT;
    } else {
        nx_proc_spawn_options options;
        nx_mgr_exec_options(&svc->unit, &options);
        nx_proc_init(&svc->reload);
        if (nx_proc_spawn_with_options(svc->unit.exec_reload, &svc->reload,
                                       svc->unit.timeout_start_sec * 1000u,
                                       &options) != NX_OK) {
            nx_mgr_set_reason(svc, "ExecReload spawn failed");
            err = NX_ERR_IO;
        } else {
            svc->reload_active = true;
            svc->reload_kill_sent = false;
            svc->reload_deadline_ms = nx_mgr_now_ms() +
                                      (uint64_t)svc->unit.timeout_stop_sec * 1000u;
            nx_mgr_set_reason(svc, "reloading");
        }
    }
    nx_mgr_emit_operation(mgr, NX_EVENT_OPERATION, name, err,
                          err == NX_OK ? "reload helper started"
                                       : (mgr == NULL ? "reload failed" : mgr->last_error));
    return err;
}
