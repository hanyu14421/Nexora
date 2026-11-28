#include "harness.h"
#include "nexora/service/graph.h"
#include "nexora/service/dependency.h"

#include <string.h>

static void init_unit(nx_unit *unit, const char *name, const char *require)
{
    nx_unit_init(unit);
    (void)snprintf(unit->name, sizeof(unit->name), "%s", name);
    if (require != NULL) {
        (void)snprintf(unit->requires[0], sizeof(unit->requires[0]), "%s", require);
        unit->requires_count = 1;
    }
}

static void nx_test_topology_and_dependents(void)
{
    nx_unit units[3];
    nx_service_graph graph;
    nx_unit_diag diag;
    size_t out[NX_UNIT_MAX];
    size_t count;

    init_unit(&units[0], "a", "shared");
    init_unit(&units[1], "b", "shared");
    init_unit(&units[2], "shared", NULL);
    NX_CHECK_INT(nx_service_graph_build(&graph, units, 3, &diag), NX_OK);
    NX_CHECK_INT(graph.count, 3);
    NX_CHECK(nx_service_graph_edge(&graph, "a", "shared"));
    NX_CHECK(nx_service_graph_edge(&graph, "b", "shared"));
    NX_CHECK(!nx_service_graph_edge(&graph, "a", "b"));

    count = nx_service_graph_dependents(&graph, "shared", out, NX_UNIT_MAX);
    NX_CHECK_INT(count, 2);
    NX_CHECK_INT(out[0], 0);
    NX_CHECK_INT(out[1], 1);

    count = nx_service_graph_requires(&graph, "a", out, NX_UNIT_MAX);
    NX_CHECK_INT(count, 1);
    NX_CHECK_INT(out[0], 2);
}

static void nx_test_plan_uses_graph(void)
{
    nx_unit units[3];
    nx_service_graph graph;
    nx_start_plan plan;
    nx_unit_diag diag;

    init_unit(&units[0], "web", "db");
    init_unit(&units[1], "db", NULL);
    init_unit(&units[2], "other", NULL);
    NX_CHECK_INT(nx_service_graph_build(&graph, units, 3, &diag), NX_OK);
    NX_CHECK_INT(nx_service_graph_plan(&graph, "web", &plan, &diag), NX_OK);
    NX_CHECK_INT(plan.count, 2);
    NX_CHECK_INT(plan.level_count, 2);
    /* db (index 1) is level 0; web (index 0) is level 1. */
    NX_CHECK_INT(plan.entries[0].index, 1);
    NX_CHECK_INT(plan.entries[0].level, 0);
    NX_CHECK_INT(plan.entries[1].index, 0);
    NX_CHECK_INT(plan.entries[1].level, 1);

    NX_CHECK_INT(nx_service_graph_plan(&graph, "ghost", &plan, &diag), NX_ERR_NOT_FOUND);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "ghost") != NULL);
}

static void nx_test_duplicate_name_rejected(void)
{
    nx_unit units[2];
    nx_service_graph graph;
    nx_unit_diag diag;

    init_unit(&units[0], "same", NULL);
    init_unit(&units[1], "same", NULL);
    NX_CHECK_INT(nx_service_graph_build(&graph, units, 2, &diag), NX_ERR_PARSE);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "duplicate") != NULL);
}

static void nx_test_cycle_is_still_rejected(void)
{
    nx_unit units[2];
    nx_service_graph graph;
    nx_start_plan plan;
    nx_unit_diag diag;

    init_unit(&units[0], "a", "b");
    init_unit(&units[1], "b", "a");
    NX_CHECK_INT(nx_service_graph_build(&graph, units, 2, &diag), NX_OK);
    NX_CHECK_INT(nx_service_graph_plan(&graph, "a", &plan, &diag), NX_ERR_CYCLE);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "cycle") != NULL);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_topology_and_dependents);
    NX_RUN(nx_test_plan_uses_graph);
    NX_RUN(nx_test_duplicate_name_rejected);
    NX_RUN(nx_test_cycle_is_still_rejected);
    NX_TEST_END();
}
