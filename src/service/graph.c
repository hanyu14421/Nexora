#define _POSIX_C_SOURCE 200809L

#include "nexora/service/graph.h"

#include <stdio.h>
#include <string.h>

void nx_service_graph_init(nx_service_graph *graph)
{
    if (graph == NULL) {
        return;
    }
    memset(graph, 0, sizeof(*graph));
}

static size_t find_name(const nx_service_graph *graph, const char *name)
{
    size_t i;

    if (graph == NULL || name == NULL) {
        return NX_UNIT_MAX;
    }
    for (i = 0; i < graph->count; i++) {
        if (strcmp(graph->units[i].name, name) == 0) {
            return i;
        }
    }
    return NX_UNIT_MAX;
}

static void add_edge(size_t *list, size_t *count, size_t idx)
{
    size_t i;

    if (*count >= NX_UNIT_MAX || idx >= NX_UNIT_MAX) {
        return;
    }
    for (i = 0; i < *count; i++) {
        if (list[i] == idx) {
            return;
        }
    }
    list[*count] = idx;
    (*count)++;
}

nx_error nx_service_graph_build(nx_service_graph *graph, const nx_unit *units, size_t count,
                                nx_unit_diag *diag)
{
    size_t i;
    size_t j;

    if (graph == NULL || units == NULL || count > NX_UNIT_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_service_graph_init(graph);
    if (count > NX_UNIT_MAX) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    for (i = 0; i < count; i++) {
        graph->units[i] = units[i];
    }
    graph->count = count;
    for (i = 0; i < count; i++) {
        nx_graph_node *node = &graph->nodes[i];
        for (j = 0; j < units[i].requires_count; j++) {
            size_t dep = find_name(graph, units[i].requires[j]);
            if (dep != NX_UNIT_MAX) {
                add_edge(node->requires, &node->requires_count, dep);
                add_edge(graph->nodes[dep].dependents,
                         &graph->nodes[dep].dependents_count, i);
            }
        }
        for (j = 0; j < units[i].wants_count; j++) {
            size_t dep = find_name(graph, units[i].wants[j]);
            if (dep != NX_UNIT_MAX) {
                add_edge(node->wants, &node->wants_count, dep);
            }
        }
    }
    /* Missing Requires is not a build error here: the planner reports it with
     * the request context. A duplicate name would make every name-based edge
     * ambiguous, so reject it while the graph is being built. */
    for (i = 0; i < count; i++) {
        for (j = i + 1; j < count; j++) {
            if (strcmp(graph->units[i].name, graph->units[j].name) == 0) {
                if (diag != NULL) {
                    diag->line = 0;
                    (void)snprintf(diag->message, sizeof(diag->message),
                                   "duplicate unit name '%s'", graph->units[i].name);
                }
                return NX_ERR_PARSE;
            }
        }
    }
    graph->built = true;
    return NX_OK;
}

nx_error nx_service_graph_plan(const nx_service_graph *graph, const char *target,
                               nx_start_plan *plan, nx_unit_diag *diag)
{
    if (graph == NULL || plan == NULL || !graph->built) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    return nx_dependency_plan(graph->units, graph->count, target, plan, diag);
}

size_t nx_service_graph_dependents(const nx_service_graph *graph, const char *name,
                                   size_t *out, size_t cap)
{
    size_t idx = find_name(graph, name);
    size_t i;
    size_t n = 0;

    if (idx == NX_UNIT_MAX || out == NULL || cap == 0) {
        return 0;
    }
    for (i = 0; i < graph->nodes[idx].dependents_count && n < cap; i++) {
        out[n++] = graph->nodes[idx].dependents[i];
    }
    return n;
}

size_t nx_service_graph_requires(const nx_service_graph *graph, const char *name,
                                 size_t *out, size_t cap)
{
    size_t idx = find_name(graph, name);
    size_t i;
    size_t n = 0;

    if (idx == NX_UNIT_MAX || out == NULL || cap == 0) {
        return 0;
    }
    for (i = 0; i < graph->nodes[idx].requires_count && n < cap; i++) {
        out[n++] = graph->nodes[idx].requires[i];
    }
    return n;
}

size_t nx_service_graph_wants(const nx_service_graph *graph, const char *name,
                              size_t *out, size_t cap)
{
    size_t idx = find_name(graph, name);
    size_t i;
    size_t n = 0;

    if (idx == NX_UNIT_MAX || out == NULL || cap == 0) {
        return 0;
    }
    for (i = 0; i < graph->nodes[idx].wants_count && n < cap; i++) {
        out[n++] = graph->nodes[idx].wants[i];
    }
    return n;
}

bool nx_service_graph_edge(const nx_service_graph *graph, const char *from, const char *to)
{
    size_t from_idx = find_name(graph, from);
    size_t to_idx = find_name(graph, to);
    size_t i;

    if (from_idx == NX_UNIT_MAX || to_idx == NX_UNIT_MAX) {
        return false;
    }
    for (i = 0; i < graph->nodes[from_idx].requires_count; i++) {
        if (graph->nodes[from_idx].requires[i] == to_idx) {
            return true;
        }
    }
    return false;
}
