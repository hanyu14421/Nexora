#include "nexora/service/manager.h"
#include "nexora/service/state.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NX_MGR_JOBS_UNITS (NX_JOB_MAX + 1u)
#define NX_MGR_JOBS_OPS 32u
#define NX_MGR_JOBS_POLLS 32u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    nx_manager mgr;
    char names[NX_MGR_JOBS_UNITS][NX_UNIT_NAME_MAX];
    nx_service_state intent[NX_MGR_JOBS_UNITS];
    size_t count;
} jobs_ctx;

static void drain_jobs(jobs_ctx *ctx)
{
    unsigned i;

    for (i = 0; i < NX_MGR_JOBS_POLLS; i++) {
        unsigned changed = nx_manager_poll(&ctx->mgr, 0);
        if (changed == 0u && nx_manager_job_count(&ctx->mgr) == 0u) {
            break;
        }
        if (nx_manager_job_count(&ctx->mgr) > NX_JOB_MAX) __builtin_trap();
    }
    if (nx_manager_job_count(&ctx->mgr) != 0u) __builtin_trap();
}

static void check_intents(jobs_ctx *ctx)
{
    for (size_t i = 0; i < ctx->count; i++) {
        nx_service_state state = nx_manager_state(&ctx->mgr, ctx->names[i]);
        if (state < NX_SERVICE_STOPPED || state > NX_SERVICE_FAILED) __builtin_trap();
        if (ctx->intent[i] == NX_SERVICE_RUNNING) {
            if (state != NX_SERVICE_RUNNING) __builtin_trap();
        } else if (state != NX_SERVICE_STOPPED) {
            __builtin_trap();
        }
    }
}

static int setup(jobs_ctx *ctx)
{
    nx_unit templates[NX_MGR_JOBS_UNITS];
    nx_unit_diag diag;
    size_t i;

    memset(ctx, 0, sizeof(*ctx));
    nx_manager_init(&ctx->mgr);
    ctx->count = NX_MGR_JOBS_UNITS;
    for (i = 0; i < NX_MGR_JOBS_UNITS; i++) {
        nx_unit_init(&templates[i]);
        (void)snprintf(templates[i].name, sizeof(templates[i].name),
                       "fuzz-job-%zu.target", i);
        (void)snprintf(ctx->names[i], sizeof(ctx->names[i]), "%s", templates[i].name);
        ctx->intent[i] = NX_SERVICE_STOPPED;
    }
    if (nx_manager_register_prepared_templates(&ctx->mgr, templates,
                                               NX_MGR_JOBS_UNITS, &diag) != NX_OK) {
        return -1;
    }
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    jobs_ctx ctx;
    size_t ops;
    size_t pos = 0;

    if (data == NULL || size == 0u) return 0;
    if (setup(&ctx) != 0) return 0;
    ops = size > NX_MGR_JOBS_OPS ? NX_MGR_JOBS_OPS : size;
    for (size_t step = 0; step < ops; step++) {
        unsigned op = data[pos] & 7u;
        size_t index = (size_t)((data[pos] >> 3u) % NX_MGR_JOBS_UNITS);
        nx_error err = NX_OK;

        pos++;
        switch (op) {
        case 0:
            err = nx_manager_start_async(&ctx.mgr, ctx.names[index],
                                         NX_ACTIVATION_EXPLICIT);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_RUNNING;
            break;
        case 1:
            err = nx_manager_stop_async(&ctx.mgr, ctx.names[index]);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_STOPPED;
            break;
        case 2:
            err = nx_manager_restart_async(&ctx.mgr, ctx.names[index]);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_RUNNING;
            break;
        case 3:
        {
            /* Burst-start every unit without polling. The ninth queued start
             * must be rejected by the bounded job queue, not silently merged. */
            {
                unsigned eligible_stopped = 0;
                unsigned rejected = 0;

                for (size_t i = 0; i < ctx.count; i++) {
                    if (nx_manager_state(&ctx.mgr, ctx.names[i]) != NX_SERVICE_RUNNING) {
                        eligible_stopped++;
                    }
                }
                for (size_t i = 0; i < ctx.count; i++) {
                    nx_error start_err = nx_manager_start_async(
                        &ctx.mgr, ctx.names[i], NX_ACTIVATION_EXPLICIT);
                    if (start_err == NX_OK) {
                        ctx.intent[i] = NX_SERVICE_RUNNING;
                    } else {
                        rejected++;
                    }
                    if (nx_manager_job_count(&ctx.mgr) > NX_JOB_MAX) __builtin_trap();
                }
                if (eligible_stopped > NX_JOB_MAX && rejected == 0u) __builtin_trap();
            }
            break;
        }
        case 4:
            (void)nx_manager_poll(&ctx.mgr, 0);
            break;
        case 5:
            err = nx_manager_start_async(&ctx.mgr, "missing.service",
                                         NX_ACTIVATION_EXPLICIT);
            if (err == NX_OK) __builtin_trap();
            err = nx_manager_stop_async(&ctx.mgr, "missing.service");
            if (err == NX_OK) __builtin_trap();
            break;
        case 6:
        {
            unsigned changed = nx_manager_poll(&ctx.mgr, 0);
            (void)changed;
            if (nx_manager_job_count(&ctx.mgr) > NX_JOB_MAX) __builtin_trap();
            break;
        }
        default:
            /* Repeated stop/start requests for the same unit must coalesce,
             * not leave an unbounded queue or a permanently busy service. */
            err = nx_manager_stop_async(&ctx.mgr, ctx.names[index]);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_STOPPED;
            err = nx_manager_start_async(&ctx.mgr, ctx.names[index],
                                         NX_ACTIVATION_EXPLICIT);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_RUNNING;
            break;
        }
        if (nx_manager_job_count(&ctx.mgr) > NX_JOB_MAX) __builtin_trap();
        drain_jobs(&ctx);
    }

    check_intents(&ctx);
    (void)nx_manager_shutdown(&ctx.mgr);
    if (nx_manager_job_count(&ctx.mgr) != 0u) __builtin_trap();
    for (size_t i = 0; i < ctx.count; i++) {
        if (nx_manager_state(&ctx.mgr, ctx.names[i]) != NX_SERVICE_STOPPED) {
            __builtin_trap();
        }
    }
    return 0;
}
