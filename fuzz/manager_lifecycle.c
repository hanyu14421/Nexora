#include "nexora/service/manager.h"
#include "nexora/service/state.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NX_MGR_LIFE_MAX 8u
#define NX_MGR_LIFE_OPS 48u
#define NX_MGR_LIFE_POLLS 24u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    nx_manager mgr;
    char names[NX_MGR_LIFE_MAX][NX_UNIT_NAME_MAX];
    nx_service_state intent[NX_MGR_LIFE_MAX];
    uint64_t last_seq[NX_MGR_LIFE_MAX];
    size_t count;
} life_ctx;

static void drain_jobs(life_ctx *ctx)
{
    unsigned i;

    for (i = 0; i < NX_MGR_LIFE_POLLS; i++) {
        unsigned changed = nx_manager_poll(&ctx->mgr, 0);
        if (changed == 0u && nx_manager_job_count(&ctx->mgr) == 0u) {
            break;
        }
    }
    if (nx_manager_job_count(&ctx->mgr) != 0u) __builtin_trap();
}

static void check_unit(life_ctx *ctx, size_t index)
{
    nx_service_observation observation;
    nx_service_transition transitions[8];
    nx_service_state state;
    bool lost = false;
    size_t n;
    size_t i;

    if (!nx_manager_service_observation(&ctx->mgr, ctx->names[index], &observation)) {
        __builtin_trap();
    }
    state = observation.state;
    if (state < NX_SERVICE_STOPPED || state > NX_SERVICE_FAILED) __builtin_trap();
    if (observation.transition_seq < ctx->last_seq[index]) __builtin_trap();

    n = nx_manager_transitions_since(&ctx->mgr, ctx->names[index], ctx->last_seq[index],
                                     transitions, 8u, &lost);
    for (i = 0; i < n; i++) {
        if (transitions[i].seq <= ctx->last_seq[index]) __builtin_trap();
        if (!nx_service_transition_allowed(transitions[i].from, transitions[i].to)) {
            __builtin_trap();
        }
        ctx->last_seq[index] = transitions[i].seq;
    }
    if (lost) ctx->last_seq[index] = observation.transition_seq;
    if (ctx->intent[index] == NX_SERVICE_RUNNING) {
        if (state != NX_SERVICE_RUNNING) __builtin_trap();
    } else if (state != NX_SERVICE_STOPPED) {
        __builtin_trap();
    }
}

static int setup(life_ctx *ctx, size_t count)
{
    nx_unit templates[NX_MGR_LIFE_MAX];
    nx_unit_diag diag;
    size_t i;

    memset(ctx, 0, sizeof(*ctx));
    nx_manager_init(&ctx->mgr);
    ctx->count = count;
    for (i = 0; i < count; i++) {
        nx_unit_init(&templates[i]);
        (void)snprintf(templates[i].name, sizeof(templates[i].name),
                       "fuzz-mgr-%zu.target", i);
        (void)snprintf(ctx->names[i], sizeof(ctx->names[i]), "%s", templates[i].name);
        ctx->intent[i] = NX_SERVICE_STOPPED;
    }
    if (nx_manager_register_prepared_templates(&ctx->mgr, templates, count, &diag) != NX_OK) {
        return -1;
    }
    if (nx_manager_count(&ctx->mgr) != count) return -1;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    life_ctx ctx;
    size_t count;
    size_t pos;
    size_t op_count;

    if (data == NULL || size < 2u) return 0;
    count = 1u + (size_t)(data[0] % NX_MGR_LIFE_MAX);
    if (setup(&ctx, count) != 0) return 0;
    pos = 1u;
    op_count = size - 1u > NX_MGR_LIFE_OPS ? NX_MGR_LIFE_OPS : size - 1u;
    for (size_t step = 0; step < op_count; step++) {
        unsigned op = data[pos] & 7u;
        size_t index = (size_t)((data[pos] >> 3u) % count);
        nx_error err = NX_ERR_INVALID_ARGUMENT;

        pos++;
        switch (op) {
        case 0:
            err = nx_manager_start_async(&ctx.mgr, ctx.names[index],
                                         NX_ACTIVATION_EXPLICIT);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_RUNNING;
            break;
        case 1:
            err = nx_manager_start(&ctx.mgr, ctx.names[index]);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_RUNNING;
            break;
        case 2:
            err = nx_manager_stop_async(&ctx.mgr, ctx.names[index]);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_STOPPED;
            break;
        case 3:
            err = nx_manager_stop(&ctx.mgr, ctx.names[index]);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_STOPPED;
            break;
        case 4:
            err = nx_manager_restart_async(&ctx.mgr, ctx.names[index]);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_RUNNING;
            break;
        case 5:
            err = nx_manager_restart(&ctx.mgr, ctx.names[index]);
            if (err == NX_OK) ctx.intent[index] = NX_SERVICE_RUNNING;
            break;
        case 6:
            err = nx_manager_start_all(&ctx.mgr);
            if (err == NX_OK) {
                for (size_t i = 0; i < count; i++) ctx.intent[i] = NX_SERVICE_RUNNING;
            }
            break;
        default:
            err = nx_manager_start_async(&ctx.mgr, "not-a-unit", NX_ACTIVATION_EXPLICIT);
            if (err == NX_OK) __builtin_trap();
            break;
        }
        (void)err;
        if (nx_manager_job_count(&ctx.mgr) > NX_JOB_MAX) __builtin_trap();
        drain_jobs(&ctx);
        for (size_t i = 0; i < count; i++) check_unit(&ctx, i);
    }
    (void)nx_manager_shutdown(&ctx.mgr);
    if (nx_manager_job_count(&ctx.mgr) != 0u) __builtin_trap();
    for (size_t i = 0; i < count; i++) {
        if (nx_manager_state(&ctx.mgr, ctx.names[i]) != NX_SERVICE_STOPPED) {
            __builtin_trap();
        }
    }
    return 0;
}
