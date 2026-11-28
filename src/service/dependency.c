#define _POSIX_C_SOURCE 200809L

#include "nexora/service/dependency.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const nx_unit *units;
    size_t count;
    bool included[NX_UNIT_MAX];
    bool edge[NX_UNIT_MAX][NX_UNIT_MAX];
    size_t included_count;
    nx_unit_diag *diag;
} plan_ctx;

static size_t find_unit(const nx_unit *units, size_t count, const char *name)
{
    size_t i;

    for (i = 0; i < count; i++) {
        if (strcmp(units[i].name, name) == 0) {
            return i;
        }
    }
    return count;
}

static void set_diag(nx_unit_diag *diag, const char *message)
{
    if (diag == NULL) {
        return;
    }
    diag->line = 0;
    (void)snprintf(diag->message, sizeof(diag->message), "%s", message);
}

static nx_error add_closure(plan_ctx *ctx, size_t idx)
{
    size_t i;
    char msg[256];

    if (ctx->included[idx]) {
        return NX_OK;
    }
    ctx->included[idx] = true;
    ctx->included_count++;
    for (i = 0; i < ctx->units[idx].requires_count; i++) {
        size_t dep = find_unit(ctx->units, ctx->count, ctx->units[idx].requires[i]);
        if (dep == ctx->count) {
            (void)snprintf(msg, sizeof(msg), "required unit '%s' (needed by '%s') not found",
                           ctx->units[idx].requires[i], ctx->units[idx].name);
            set_diag(ctx->diag, msg);
            return NX_ERR_NOT_FOUND;
        }
        if (add_closure(ctx, dep) != NX_OK) {
            return NX_ERR_NOT_FOUND;
        }
    }
    for (i = 0; i < ctx->units[idx].wants_count; i++) {
        size_t dep = find_unit(ctx->units, ctx->count, ctx->units[idx].wants[i]);
        if (dep == ctx->count) {
            continue;
        }
        if (add_closure(ctx, dep) != NX_OK) {
            return NX_ERR_NOT_FOUND;
        }
    }
    return NX_OK;
}

static size_t find_in_list(const char *list, size_t count, const char *name)
{
    size_t i;

    for (i = 0; i < count; i++) {
        if (strcmp(list + i * NX_UNIT_NAME_MAX, name) == 0) {
            return i;
        }
    }
    return count;
}

static void build_edges(plan_ctx *ctx)
{
    size_t i;
    size_t j;

    for (i = 0; i < ctx->count; i++) {
        if (!ctx->included[i]) {
            continue;
        }
        for (j = 0; j < ctx->units[i].requires_count; j++) {
            size_t dep = find_unit(ctx->units, ctx->count, ctx->units[i].requires[j]);
            if (dep < ctx->count && ctx->included[dep]) {
                ctx->edge[dep][i] = true;
            }
        }
        for (j = 0; j < ctx->units[i].wants_count; j++) {
            size_t dep = find_unit(ctx->units, ctx->count, ctx->units[i].wants[j]);
            if (dep < ctx->count && ctx->included[dep]) {
                ctx->edge[dep][i] = true;
            }
        }
        for (j = 0; j < ctx->units[i].after_count; j++) {
            size_t dep = find_unit(ctx->units, ctx->count, ctx->units[i].after[j]);
            if (dep < ctx->count && ctx->included[dep]) {
                ctx->edge[dep][i] = true;
            }
        }
        for (j = 0; j < ctx->units[i].before_count; j++) {
            size_t dep = find_unit(ctx->units, ctx->count, ctx->units[i].before[j]);
            if (dep < ctx->count && ctx->included[dep]) {
                ctx->edge[i][dep] = true;
            }
        }
    }
}

static nx_error check_conflicts(plan_ctx *ctx)
{
    size_t i;
    size_t j;

    for (i = 0; i < ctx->count; i++) {
        if (!ctx->included[i]) {
            continue;
        }
        for (j = i + 1; j < ctx->count; j++) {
            char msg[256];
            if (!ctx->included[j]) {
                continue;
            }
            if (find_in_list((const char *)ctx->units[i].conflicts, ctx->units[i].conflicts_count,
                             ctx->units[j].name) < ctx->units[i].conflicts_count ||
                find_in_list((const char *)ctx->units[j].conflicts, ctx->units[j].conflicts_count,
                             ctx->units[i].name) < ctx->units[j].conflicts_count) {
                (void)snprintf(msg, sizeof(msg), "conflicting units requested together: '%s' and '%s'",
                               ctx->units[i].name, ctx->units[j].name);
                set_diag(ctx->diag, msg);
                return NX_ERR_CONFLICT;
            }
        }
    }
    return NX_OK;
}

static nx_error cycle_visit(plan_ctx *ctx, size_t idx, unsigned char *color, size_t *stack,
                            size_t *depth)
{
    size_t i;
    size_t s;

    color[idx] = 1;
    stack[(*depth)++] = idx;
    for (i = 0; i < ctx->count; i++) {
        if (!ctx->included[i] || !ctx->edge[idx][i]) {
            continue;
        }
        if (color[i] == 1) {
            char msg[256];
            size_t start = 0;
            size_t len = 0;
            for (s = 0; s < *depth; s++) {
                if (stack[s] == i) {
                    start = s;
                    break;
                }
            }
            len += (size_t)snprintf(msg + len, sizeof(msg) - len, "dependency cycle: ");
            for (s = start; s < *depth && len < sizeof(msg); s++) {
                len += (size_t)snprintf(msg + len, sizeof(msg) - len, "%s -> ",
                                        ctx->units[stack[s]].name);
            }
            if (len < sizeof(msg)) {
                (void)snprintf(msg + len, sizeof(msg) - len, "%s", ctx->units[i].name);
            }
            set_diag(ctx->diag, msg);
            return NX_ERR_CYCLE;
        }
        if (color[i] == 0) {
            nx_error err = cycle_visit(ctx, i, color, stack, depth);
            if (err != NX_OK) {
                return err;
            }
        }
    }
    (*depth)--;
    color[idx] = 2;
    return NX_OK;
}

static nx_error detect_cycle(plan_ctx *ctx)
{
    unsigned char color[NX_UNIT_MAX];
    size_t stack[NX_UNIT_MAX];
    size_t i;

    memset(color, 0, sizeof(color));
    for (i = 0; i < ctx->count; i++) {
        size_t depth = 0;
        if (ctx->included[i] && color[i] == 0) {
            nx_error err = cycle_visit(ctx, i, color, stack, &depth);
            if (err != NX_OK) {
                return err;
            }
        }
    }
    return NX_OK;
}

static nx_error build_plan(plan_ctx *ctx, nx_start_plan *plan)
{
    size_t i;
    size_t j;
    size_t level[NX_UNIT_MAX];
    size_t indegree[NX_UNIT_MAX];
    size_t queue[NX_UNIT_MAX];
    size_t head = 0;
    size_t tail = 0;
    size_t processed = 0;
    size_t max_level = 0;

    build_edges(ctx);
    if (check_conflicts(ctx) != NX_OK) {
        return NX_ERR_CONFLICT;
    }
    if (detect_cycle(ctx) != NX_OK) {
        return NX_ERR_CYCLE;
    }
    memset(level, 0, sizeof(level));
    memset(indegree, 0, sizeof(indegree));
    for (i = 0; i < ctx->count; i++) {
        if (!ctx->included[i]) {
            continue;
        }
        for (j = 0; j < ctx->count; j++) {
            if (ctx->included[j] && ctx->edge[j][i]) {
                indegree[i]++;
            }
        }
    }
    for (i = 0; i < ctx->count; i++) {
        if (ctx->included[i] && indegree[i] == 0) {
            queue[tail++] = i;
        }
    }
    while (head < tail) {
        size_t u = queue[head++];
        processed++;
        for (j = 0; j < ctx->count; j++) {
            if (ctx->included[j] && ctx->edge[u][j] && indegree[j] > 0) {
                if (level[j] < level[u] + 1) {
                    level[j] = level[u] + 1;
                }
                indegree[j]--;
                if (indegree[j] == 0) {
                    queue[tail++] = j;
                }
            }
        }
    }
    if (processed != ctx->included_count) {
        set_diag(ctx->diag, "dependency graph could not be ordered");
        return NX_ERR_CYCLE;
    }
    plan->count = 0;
    plan->level_count = 0;
    for (i = 0; i < ctx->count; i++) {
        if (ctx->included[i] && level[i] > max_level) {
            max_level = level[i];
        }
    }
    plan->level_count = max_level + 1;
    for (size_t lv = 0; lv < plan->level_count; lv++) {
        for (i = 0; i < ctx->count; i++) {
            if (ctx->included[i] && level[i] == lv) {
                plan->entries[plan->count].index = i;
                plan->entries[plan->count].level = lv;
                plan->count++;
            }
        }
    }
    return NX_OK;
}

static void plan_ctx_init(plan_ctx *ctx, const nx_unit *units, size_t count,
                          nx_unit_diag *diag)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->units = units;
    ctx->count = count;
    ctx->diag = diag;
    if (diag != NULL) {
        diag->line = 0;
        diag->message[0] = '\0';
    }
}

static nx_error include_all(plan_ctx *ctx)
{
    size_t i;
    size_t j;

    ctx->included_count = ctx->count;
    for (i = 0; i < ctx->count; i++) {
        ctx->included[i] = true;
    }
    for (i = 0; i < ctx->count; i++) {
        for (j = 0; j < ctx->units[i].requires_count; j++) {
            if (find_unit(ctx->units, ctx->count, ctx->units[i].requires[j]) == ctx->count) {
                char msg[192];
                (void)snprintf(msg, sizeof(msg), "required unit '%s' (needed by '%s') not found",
                               ctx->units[i].requires[j], ctx->units[i].name);
                set_diag(ctx->diag, msg);
                return NX_ERR_NOT_FOUND;
            }
        }
    }
    return NX_OK;
}

nx_error nx_dependency_plan(const nx_unit *units, size_t count, const char *target,
                            nx_start_plan *plan, nx_unit_diag *diag)
{
    plan_ctx ctx;

    if (units == NULL || plan == NULL || count == 0 || count > NX_UNIT_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    plan_ctx_init(&ctx, units, count, diag);
    if (target != NULL) {
        size_t idx = find_unit(units, count, target);
        if (idx == count) {
            char msg[128];
            (void)snprintf(msg, sizeof(msg), "unknown unit '%s'", target);
            set_diag(diag, msg);
            return NX_ERR_NOT_FOUND;
        }
        if (add_closure(&ctx, idx) != NX_OK) {
            return NX_ERR_NOT_FOUND;
        }
    } else if (include_all(&ctx) != NX_OK) {
        return NX_ERR_NOT_FOUND;
    }
    return build_plan(&ctx, plan);
}

nx_error nx_dependency_plan_from_index(const nx_unit *units, size_t count, size_t target,
                                       nx_start_plan *plan, nx_unit_diag *diag)
{
    plan_ctx ctx;

    if (units == NULL || plan == NULL || count == 0 || count > NX_UNIT_MAX ||
        target >= count) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    plan_ctx_init(&ctx, units, count, diag);
    if (add_closure(&ctx, target) != NX_OK) {
        return NX_ERR_NOT_FOUND;
    }
    return build_plan(&ctx, plan);
}
