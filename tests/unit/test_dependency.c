#include "harness.h"

#include "nexora/service/dependency.h"

static void named_unit(nx_unit *u, const char *name)
{
    nx_unit_init(u);
    (void)snprintf(u->name, sizeof(u->name), "%s", name);
    (void)snprintf(u->exec_start, sizeof(u->exec_start), "/bin/true");
}

static size_t add_requires(nx_unit *u, const char *name)
{
    (void)snprintf(u->requires[u->requires_count], NX_UNIT_NAME_MAX, "%s", name);
    return u->requires_count++;
}

static size_t add_wants(nx_unit *u, const char *name)
{
    (void)snprintf(u->wants[u->wants_count], NX_UNIT_NAME_MAX, "%s", name);
    return u->wants_count++;
}

static size_t add_after(nx_unit *u, const char *name)
{
    (void)snprintf(u->after[u->after_count], NX_UNIT_NAME_MAX, "%s", name);
    return u->after_count++;
}

static size_t add_before(nx_unit *u, const char *name)
{
    (void)snprintf(u->before[u->before_count], NX_UNIT_NAME_MAX, "%s", name);
    return u->before_count++;
}

static void nx_test_requires_orders_and_expands(void)
{
    nx_unit units[3];
    nx_start_plan plan;
    nx_unit_diag diag;

    named_unit(&units[0], "web");
    named_unit(&units[1], "db");
    named_unit(&units[2], "unrelated");
    (void)add_requires(&units[0], "db");
    NX_CHECK_INT(nx_dependency_plan(units, 3, "web", &plan, &diag), NX_OK);
    NX_CHECK_INT(plan.count, 2);
    NX_CHECK_INT(plan.level_count, 2);
    NX_CHECK_STR(units[plan.entries[0].index].name, "db");
    NX_CHECK_INT(plan.entries[0].level, 0);
    NX_CHECK_STR(units[plan.entries[1].index].name, "web");
    NX_CHECK_INT(plan.entries[1].level, 1);
}

static void nx_test_wants_absent_is_ignored(void)
{
    nx_unit units[1];
    nx_start_plan plan;
    nx_unit_diag diag;

    named_unit(&units[0], "web");
    (void)add_wants(&units[0], "ghost");
    NX_CHECK_INT(nx_dependency_plan(units, 1, "web", &plan, &diag), NX_OK);
    NX_CHECK_INT(plan.count, 1);
}

static void nx_test_missing_requires_is_error(void)
{
    nx_unit units[1];
    nx_start_plan plan;
    nx_unit_diag diag;

    named_unit(&units[0], "web");
    (void)add_requires(&units[0], "ghost");
    NX_CHECK_INT(nx_dependency_plan(units, 1, "web", &plan, &diag), NX_ERR_NOT_FOUND);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "ghost") != NULL);
}

static void nx_test_cycle_is_reported(void)
{
    nx_unit units[2];
    nx_start_plan plan;
    nx_unit_diag diag;

    named_unit(&units[0], "a");
    named_unit(&units[1], "b");
    (void)add_requires(&units[0], "b");
    (void)add_requires(&units[1], "a");
    NX_CHECK_INT(nx_dependency_plan(units, 2, "a", &plan, &diag), NX_ERR_CYCLE);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "dependency cycle") != NULL);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "a") != NULL);
}

static void nx_test_conflicts_are_rejected(void)
{
    nx_unit units[2];
    nx_start_plan plan;
    nx_unit_diag diag;

    named_unit(&units[0], "a");
    named_unit(&units[1], "b");
    (void)snprintf(units[0].conflicts[0], NX_UNIT_NAME_MAX, "b");
    units[0].conflicts_count = 1;
    NX_CHECK_INT(nx_dependency_plan(units, 2, NULL, &plan, &diag), NX_ERR_CONFLICT);
    NX_CHECK(strstr(nx_unit_diag_message(&diag), "a") != NULL);
}

static void nx_test_before_and_after_levels(void)
{
    nx_unit units[2];
    nx_start_plan plan;
    nx_unit_diag diag;

    named_unit(&units[0], "a");
    named_unit(&units[1], "b");
    (void)add_before(&units[0], "b");
    NX_CHECK_INT(nx_dependency_plan(units, 2, NULL, &plan, &diag), NX_OK);
    NX_CHECK_INT(plan.count, 2);
    NX_CHECK_STR(units[plan.entries[0].index].name, "a");
    NX_CHECK_STR(units[plan.entries[1].index].name, "b");

    named_unit(&units[0], "a");
    named_unit(&units[1], "b");
    (void)add_after(&units[0], "b");
    NX_CHECK_INT(nx_dependency_plan(units, 2, NULL, &plan, &diag), NX_OK);
    NX_CHECK_STR(units[plan.entries[0].index].name, "b");
    NX_CHECK_STR(units[plan.entries[1].index].name, "a");
}

static void nx_test_unknown_target(void)
{
    nx_unit units[1];
    nx_start_plan plan;
    nx_unit_diag diag;

    named_unit(&units[0], "a");
    NX_CHECK_INT(nx_dependency_plan(units, 1, "ghost", &plan, &diag), NX_ERR_NOT_FOUND);
}

static void nx_test_index_target_carries_transient_unit(void)
{
    nx_unit units[4];
    nx_start_plan plan;
    nx_unit_diag diag;

    named_unit(&units[0], "svc");
    named_unit(&units[1], "dep");
    named_unit(&units[2], "svc");
    named_unit(&units[3], "extra_dep");
    (void)add_requires(&units[0], "dep");
    (void)add_requires(&units[2], "extra_dep");
    NX_CHECK_INT(nx_dependency_plan_from_index(units, 4, 2, &plan, &diag), NX_OK);
    NX_CHECK_INT(plan.count, 2);
    NX_CHECK_STR(units[plan.entries[0].index].name, "extra_dep");
    NX_CHECK_INT(plan.entries[0].level, 0);
    NX_CHECK_INT(plan.entries[1].index, 2);
    NX_CHECK_INT(plan.entries[1].level, 1);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_requires_orders_and_expands);
    NX_RUN(nx_test_wants_absent_is_ignored);
    NX_RUN(nx_test_missing_requires_is_error);
    NX_RUN(nx_test_cycle_is_reported);
    NX_RUN(nx_test_conflicts_are_rejected);
    NX_RUN(nx_test_before_and_after_levels);
    NX_RUN(nx_test_unknown_target);
    NX_RUN(nx_test_index_target_carries_transient_unit);
    NX_TEST_END();
}
