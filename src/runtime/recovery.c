#define _POSIX_C_SOURCE 200809L

#include "recovery-internal.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define NX_BOOT_START_BUDGET_MS 10000u

static uint64_t monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void recovery_emit(nx_runtime *runtime, const char *unit, nx_error result,
                          const char *message)
{
    nx_event event;

    memset(&event, 0, sizeof(event));
    event.type = NX_EVENT_OPERATION;
    (void)snprintf(event.module, sizeof(event.module), "recovery");
    (void)snprintf(event.unit, sizeof(event.unit), "%s", unit == NULL ? "" : unit);
    event.result = result;
    event.request_id = nx_manager_request_id(&runtime->manager);
    (void)snprintf(event.message, sizeof(event.message), "%s", message == NULL ? "" : message);
    (void)nx_event_bus_publish(&runtime->events, event);
    (void)nx_event_bus_publish(&runtime->log_events, event);
}

static void set_reason(nx_runtime *runtime, const char *reason)
{
    (void)snprintf(runtime->recovery_reason, sizeof(runtime->recovery_reason), "%s",
                   reason == NULL ? "boot failure" : reason);
}

static void fail_closed(nx_runtime *runtime, const char *reason)
{
    set_reason(runtime, reason);
    runtime->recovery_done = true;
    runtime->recovery_active = false;
    recovery_emit(runtime, runtime->boot_unit, NX_ERR_UNSUPPORTED, reason);
    (void)nx_runtime_request_shutdown(runtime, "poweroff");
}

nx_error nx_runtime_ipc_recovery_request(const char *reason, void *ctx)
{
    return nx_runtime_request_recovery((nx_runtime *)ctx,
                                      reason == NULL || reason[0] == '\0'
                                          ? "control plane recovery request"
                                          : reason);
}

nx_error nx_runtime_configure_boot(nx_runtime *runtime, const char *boot,
                                   const char *recovery)
{
    if (runtime == NULL || !runtime->loaded) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    runtime->boot_unit[0] = '\0';
    runtime->recovery_unit[0] = '\0';
    if (boot != NULL && boot[0] != '\0' && strcmp(boot, "none") != 0) {
        if (nx_manager_find_const(&runtime->manager, boot) == NULL) {
            return NX_ERR_NOT_FOUND;
        }
        (void)snprintf(runtime->boot_unit, sizeof(runtime->boot_unit), "%s", boot);
    }
    if (recovery != NULL && recovery[0] != '\0' && strcmp(recovery, "none") != 0) {
        if (runtime->boot_unit[0] == '\0') {
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (strcmp(recovery, runtime->boot_unit) == 0) {
            return NX_ERR_INVALID_ARGUMENT;
        }
        if (nx_manager_find_const(&runtime->manager, recovery) == NULL) {
            return NX_ERR_NOT_FOUND;
        }
        (void)snprintf(runtime->recovery_unit, sizeof(runtime->recovery_unit), "%s",
                       recovery);
    }
    return NX_OK;
}

nx_error nx_runtime_start_boot(nx_runtime *runtime)
{
    nx_error err;

    if (runtime == NULL || !runtime->started) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (runtime->boot_unit[0] == '\0' || runtime->boot_requested) {
        return NX_OK;
    }
    runtime->boot_requested = true;
    runtime->boot_start_deadline_ms = monotonic_ms() + NX_BOOT_START_BUDGET_MS;
    nx_manager_set_request_id(&runtime->manager, 0);
    err = nx_manager_start_runtime_async(&runtime->manager, runtime->boot_unit,
                                         NX_ACTIVATION_EXPLICIT);
    if (err != NX_OK) {
        runtime->boot_failed = true;
        runtime->recovery_requested = true;
        set_reason(runtime, "boot unit start request failed");
        recovery_emit(runtime, runtime->boot_unit, err, "boot start request failed");
    }
    return err;
}

nx_error nx_runtime_request_recovery(nx_runtime *runtime, const char *reason)
{
    if (runtime == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    if (runtime->recovery_unit[0] == '\0') {
        return NX_ERR_UNSUPPORTED;
    }
    if (runtime->shutdown_requested || runtime->stopping) {
        return NX_ERR_CONFLICT;
    }
    if (runtime->recovery_requested || runtime->recovery_attempted) {
        return NX_ERR_CONFLICT;
    }
    set_reason(runtime, reason == NULL ? "manual recovery request" : reason);
    runtime->recovery_requested = true;
    return NX_OK;
}

void nx_runtime_set_recovery_prompt(nx_runtime *runtime, nx_recovery_prompt_fn prompt,
                                    void *ctx)
{
    if (runtime == NULL) {
        return;
    }
    runtime->recovery_prompt = prompt;
    runtime->recovery_prompt_ctx = ctx;
    runtime->recovery_prompted = false;
}

bool nx_runtime_recovery_active(const nx_runtime *runtime)
{
    return runtime != NULL && runtime->recovery_active;
}

const char *nx_runtime_recovery_reason(const nx_runtime *runtime)
{
    return runtime == NULL ? "" : runtime->recovery_reason;
}

static nx_error enter_recovery(nx_runtime *runtime)
{
    nx_error err;
    nx_error stop_err;

    runtime->recovery_requested = false;
    runtime->recovery_attempted = true;
    if (runtime->recovery_unit[0] == '\0') {
        runtime->recovery_unsupported = true;
        fail_closed(runtime, "boot failure and no recovery unit configured");
        return NX_ERR_UNSUPPORTED;
    }
    /* Dinit cancels the failed boot transaction before starting recovery.
     * Stopping every managed unit also releases partially started boot
     * dependencies; the recovery service is started after that transaction
     * reaches a clean stop. */
    stop_err = nx_manager_shutdown(&runtime->manager);
    if (stop_err != NX_OK) {
        runtime->recovery_active = false;
        runtime->recovery_done = true;
        recovery_emit(runtime, runtime->boot_unit, stop_err,
                      "cannot stop failed boot transaction before recovery");
        (void)nx_runtime_request_shutdown(runtime, "poweroff");
        return stop_err;
    }
    runtime->recovery_active = true;
    runtime->recovery_reached_running = false;
    nx_manager_set_request_id(&runtime->manager, 0);
    err = nx_manager_start_runtime_async(&runtime->manager, runtime->recovery_unit,
                                         NX_ACTIVATION_EXPLICIT);
    if (err != NX_OK) {
        runtime->recovery_active = false;
        runtime->recovery_done = true;
        recovery_emit(runtime, runtime->recovery_unit, err, "recovery start failed");
        (void)nx_runtime_request_shutdown(runtime, "poweroff");
        return err;
    }
    recovery_emit(runtime, runtime->recovery_unit, NX_OK,
                  runtime->recovery_reason);
    return NX_OK;
}

void nx_runtime_recovery_step(nx_runtime *runtime)
{
    nx_service_state state;
    uint64_t now;

    if (runtime == NULL || !runtime->started || runtime->shutdown_requested) {
        return;
    }
    now = monotonic_ms();
    if (runtime->boot_requested && !runtime->boot_reached_running &&
        !runtime->boot_failed) {
        state = nx_manager_state(&runtime->manager, runtime->boot_unit);
        if (state == NX_SERVICE_RUNNING) {
            runtime->boot_reached_running = true;
            recovery_emit(runtime, runtime->boot_unit, NX_OK, "boot target reached");
        } else if (state == NX_SERVICE_FAILED) {
            runtime->boot_failed = true;
            runtime->recovery_requested = true;
            set_reason(runtime, "boot target failed before reaching running");
        } else if (state == NX_SERVICE_STOPPED &&
                   !nx_manager_service_busy(&runtime->manager, runtime->boot_unit)) {
            /* A group whose dependency plan failed settles at STOPPED without
             * ever reaching RUNNING. The manager's busy flag distinguishes
             * that terminal answer from "start job not polled yet"; the
             * deadline still covers a start job that remains busy too long. */
            runtime->boot_failed = true;
            runtime->recovery_requested = true;
            set_reason(runtime, now >= runtime->boot_start_deadline_ms
                                  ? "boot target did not reach running before deadline"
                                  : "boot target stopped without reaching running");
        }
        if (!runtime->boot_reached_running && !runtime->boot_failed &&
            now >= runtime->boot_start_deadline_ms) {
            /* The manager may stay STARTING/queued without a terminal state;
             * the boot budget must still end the transaction. */
            runtime->boot_failed = true;
            runtime->recovery_requested = true;
            set_reason(runtime, "boot target did not reach running before deadline");
        }
    } else if (runtime->boot_requested && runtime->boot_reached_running &&
               !runtime->boot_failed) {
        state = nx_manager_state(&runtime->manager, runtime->boot_unit);
        if (state == NX_SERVICE_FAILED) {
            runtime->boot_failed = true;
            runtime->recovery_requested = true;
            set_reason(runtime, "boot target failed after running");
        }
    }

    if (runtime->recovery_requested && runtime->recovery_prompt != NULL &&
        !runtime->recovery_prompted && !runtime->recovery_attempted) {
        int choice;

        runtime->recovery_prompted = true;
        choice = runtime->recovery_prompt(runtime->recovery_prompt_ctx,
                                          runtime->recovery_reason,
                                          runtime->recovery_unit[0] != '\0');
        if (choice == NX_RECOVERY_PROMPT_ABORTED) {
            /* Let the main loop process the pending lifecycle signal. */
            runtime->recovery_prompted = false;
            return;
        }
        switch (choice == 0 ? 0 : tolower(choice)) {
        case 'r':
            (void)nx_runtime_request_shutdown(runtime, "reboot");
            runtime->recovery_requested = false;
            break;
        case 'p':
            (void)nx_runtime_request_shutdown(runtime, "poweroff");
            runtime->recovery_requested = false;
            break;
        case 'h':
            (void)nx_runtime_request_shutdown(runtime, "halt");
            runtime->recovery_requested = false;
            break;
        case 'e':
            if (runtime->recovery_unit[0] == '\0') {
                (void)nx_runtime_request_shutdown(runtime, "poweroff");
                runtime->recovery_requested = false;
            }
            break;
        default:
            if (runtime->recovery_unit[0] == '\0') {
                (void)nx_runtime_request_shutdown(runtime, "poweroff");
                runtime->recovery_requested = false;
            }
            break;
        }
    }
    if (runtime->recovery_requested && !runtime->recovery_attempted) {
        (void)enter_recovery(runtime);
    }
    if (!runtime->recovery_active || runtime->recovery_done) {
        return;
    }
    state = nx_manager_state(&runtime->manager, runtime->recovery_unit);
    if (state == NX_SERVICE_RUNNING) {
        runtime->recovery_reached_running = true;
    } else if (state == NX_SERVICE_FAILED) {
        runtime->recovery_active = false;
        runtime->recovery_done = true;
        recovery_emit(runtime, runtime->recovery_unit, NX_ERR_IO, "recovery service failed");
    } else if (state == NX_SERVICE_STOPPED &&
               !nx_manager_service_busy(&runtime->manager, runtime->recovery_unit)) {
        if (runtime->recovery_reached_running) {
            runtime->recovery_active = false;
            runtime->recovery_done = true;
            recovery_emit(runtime, runtime->recovery_unit, NX_OK,
                          "recovery service exited");
        } else {
            fail_closed(runtime, "recovery service stopped before reaching running");
        }
    }
}
