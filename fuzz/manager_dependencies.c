#include "nexora/service/manager.h"
#include "nexora/service/state.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NX_MGR_DEPS_UNITS 8u
#define NX_MGR_DEPS_OPS 24u
#define NX_MGR_DEPS_POLLS 32u

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

typedef struct {
    nx_manager mgr;
    char names[NX_MGR_DEPS_UNITS][NX_UNIT_NAME_MAX];
    size_t count;
    size_t pos;
} deps_ctx;

static void drain_jobs(deps_ctx *ctx)
{
    unsigned i;

    for (i = 0; i < NX_MGR_DEPS_POLLS; i++) {
        unsigned changed = nx_manager_poll(&ctx->mgr, 0);
        if (changed == 0u && nx_manager_job_count(&ctx->mgr) == 0u) {
            break;
        }
        if (nx_manager_job_count(&ctx->mgr) > NX_JOB_MAX) __builtin_trap();
    }
    if (nx_manager_job_count(&ctx->mgr) != 0u) __builtin_trap();
}

static const char *pick_name(deps_ctx *ctx, const uint8_t *data, size_t size,
                             char *scratch, size_t cap)
{
    unsigned selector;

    if (ctx->pos >= size) return "";
    selector = data[ctx->pos++];
    switch (selector & 3u) {
    case 0:
        (void)snprintf(scratch, cap, "dep-%u.target", (unsigned)(selector % ctx->count));
        return scratch;
    case 1:
        (void)snprintf(scratch, cap, "missing-%u.service", selector % 13u);
        return scratch;
    case 2:
        return "";
    default:
        memset(scratch, 'x', cap - 1u);
        scratch[cap - 1u] = '\0';
        return scratch;
    }
}

static void fill_deps(deps_ctx *ctx, nx_unit *unit, char names[][NX_UNIT_NAME_MAX],
                      size_t *count, const uint8_t *data, size_t size)
{
    unsigned raw;
    size_t wanted;
    size_t stored;
    char scratch[128];

    raw = ctx->pos < size ? data[ctx->pos++] : 0u;
    wanted = (size_t)(raw % 10u);
    *count = wanted;
    stored = wanted > NX_UNIT_DEPS_MAX ? NX_UNIT_DEPS_MAX : wanted;
    for (size_t i = 0; i < stored; i++) {
        const char *name = pick_name(ctx, data, size, scratch, sizeof(scratch));
        (void)snprintf(names[i], NX_UNIT_NAME_MAX, "%s", name);
    }
    (void)unit;
}

static int setup(deps_ctx *ctx, const uint8_t *data, size_t size)
{
    nx_unit templates[NX_MGR_DEPS_UNITS];
    nx_unit_diag diag;
    size_t i;

    memset(ctx, 0, sizeof(*ctx));
    nx_manager_init(&ctx->mgr);
    ctx->count = 2u + (size_t)(data[0] % (NX_MGR_DEPS_UNITS - 1u));
    ctx->pos = 1u;
    for (i = 0; i < ctx->count; i++) {
        nx_unit_init(&templates[i]);
        (void)snprintf(templates[i].name, sizeof(templates[i].name),
                       "dep-%zu.target", i);
        (void)snprintf(ctx->names[i], sizeof(ctx->names[i]), "%s", templates[i].name);
        fill_deps(ctx, &templates[i], templates[i].requires,
                  &templates[i].requires_count, data, size);
        fill_deps(ctx, &templates[i], templates[i].wants,
                  &templates[i].wants_count, data, size);
        fill_deps(ctx, &templates[i], templates[i].after,
                  &templates[i].after_count, data, size);
        fill_deps(ctx, &templates[i], templates[i].before,
                  &templates[i].before_count, data, size);
        fill_deps(ctx, &templates[i], templates[i].conflicts,
                  &templates[i].conflicts_count, data, size);
    }
    if (nx_manager_register_prepared_templates(&ctx->mgr, templates, ctx->count,
                                               &diag) != NX_OK) {
        return -1;
    }
    if (nx_manager_count(&ctx->mgr) != ctx->count) return -1;
    if (nx_manager_graph(&ctx->mgr) == NULL) return -1;
    return 0;
}

static bool dependency_named(const deps_ctx *ctx, const char *name, size_t *index)
{
    for (size_t i = 0; i < ctx->count; i++) {
        if (strcmp(ctx->names[i], name) == 0) {
            *index = i;
            return true;
        }
    }
    return false;
}

static void check_running_invariants(deps_ctx *ctx)
{
    for (size_t i = 0; i < ctx->count; i++) {
        const nx_service *svc = nx_manager_find_const(&ctx->mgr, ctx->names[i]);
        size_t j;

        if (svc == NULL) __builtin_trap();
        if (nx_manager_state(&ctx->mgr, ctx->names[i]) != NX_SERVICE_RUNNING) continue;
        for (j = 0; j < svc->unit.requires_count && j < NX_UNIT_DEPS_MAX; j++) {
            size_t dep_index;
            /* A missing Requires must fail the start, so a RUNNING target can
             * never silently omit a required dependency. */
            if (!dependency_named(ctx, svc->unit.requires[j], &dep_index)) {
                __builtin_trap();
            }
            if (nx_manager_state(&ctx->mgr, ctx->names[dep_index]) != NX_SERVICE_RUNNING) {
                __builtin_trap();
            }
        }
        for (j = 0; j < svc->unit.conflicts_count && j < NX_UNIT_DEPS_MAX; j++) {
            size_t other;
            if (!dependency_named(ctx, svc->unit.conflicts[j], &other)) continue;
            if (other != i &&
                nx_manager_state(&ctx->mgr, ctx->names[other]) == NX_SERVICE_RUNNING) {
                __builtin_trap();
            }
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    deps_ctx ctx;
    size_t ops;

    if (data == NULL || size < 2u) return 0;
    if (setup(&ctx, data, size) != 0) return 0;
    ops = (size - ctx.pos) > NX_MGR_DEPS_OPS ? NX_MGR_DEPS_OPS : size - ctx.pos;
    for (size_t step = 0; step < ops; step++) {
        uint8_t op = data[ctx.pos++];
        size_t index = (size_t)(op % ctx.count);
        nx_error err;

        switch ((op >> 6) & 3u) {
        case 0:
            err = nx_manager_start_async(&ctx.mgr, ctx.names[index],
                                         NX_ACTIVATION_EXPLICIT);
            (void)err;
            break;
        case 1:
            err = nx_manager_stop_async(&ctx.mgr, ctx.names[index]);
            (void)err;
            break;
        case 2:
            err = nx_manager_restart_async(&ctx.mgr, ctx.names[index]);
            (void)err;
            break;
        default:
            /* The dependency plan is the only scheduling decision for this
             * operation; no unit is started directly by the harness. */
            err = nx_manager_start_all(&ctx.mgr);
            (void)err;
            break;
        }
        drain_jobs(&ctx);
        check_running_invariants(&ctx);
    }
    (void)nx_manager_shutdown(&ctx.mgr);
    if (nx_manager_job_count(&ctx.mgr) != 0u) __builtin_trap();
    for (size_t i = 0; i < ctx.count; i++) {
        if (nx_manager_state(&ctx.mgr, ctx.names[i]) != NX_SERVICE_STOPPED) {
            __builtin_trap();
        }
    }
    return 0;
}
