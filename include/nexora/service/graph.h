/* Runtime dependency graph.
 *
 * The graph is built once from the loaded unit table and kept by the manager
 * for the lifetime of the process. It stores the topology that the scheduler
 * uses every time it starts or stops a unit: Requires edges (strong),
 * Wants edges (weak), After/Before ordering edges and Conflicts edges.
 * A start plan is a query over this graph; it is no longer reconstructed by
 * copying the unit table for every request.
 *
 * The graph is topology only. Runtime reference counts are derived from the
 * manager's current states so that a shared dependency can be released only
 * when no active dependent still requires it.
 */
#ifndef NEXORA_SERVICE_GRAPH_H
#define NEXORA_SERVICE_GRAPH_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"
#include "nexora/config/unit.h"
#include "nexora/service/dependency.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t requires[NX_UNIT_MAX];
    size_t requires_count;
    size_t wants[NX_UNIT_MAX];
    size_t wants_count;
    size_t dependents[NX_UNIT_MAX]; /* units whose Requires names this unit */
    size_t dependents_count;
} nx_graph_node;

typedef struct {
    nx_unit units[NX_UNIT_MAX];
    nx_graph_node nodes[NX_UNIT_MAX];
    size_t count;
    bool built;
} nx_service_graph;

void nx_service_graph_init(nx_service_graph *graph);

/* Rebuild nodes and ordered edges. The graph keeps a copy of the units; the
 * manager's service table remains the lifecycle owner. */
nx_error nx_service_graph_build(nx_service_graph *graph, const nx_unit *units, size_t count,
                                nx_unit_diag *diag);

/* Plan a start closure for `target`, or for every unit when target is NULL.
 * Delegates closure/cycle/conflict validation to the dependency planner while
 * using this graph's stored topology. */
nx_error nx_service_graph_plan(const nx_service_graph *graph, const char *target,
                               nx_start_plan *plan, nx_unit_diag *diag);

/* Reverse edges: units that hard-require `name`. */
size_t nx_service_graph_dependents(const nx_service_graph *graph, const char *name,
                                   size_t *out, size_t cap);
size_t nx_service_graph_requires(const nx_service_graph *graph, const char *name,
                                 size_t *out, size_t cap);
size_t nx_service_graph_wants(const nx_service_graph *graph, const char *name,
                              size_t *out, size_t cap);
bool nx_service_graph_edge(const nx_service_graph *graph, const char *from, const char *to);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_SERVICE_GRAPH_H */
