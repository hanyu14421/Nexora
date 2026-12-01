#include "harness.h"

#include <stdio.h>

#include "nexora/service/manager.h"

static void drain_jobs(nx_manager *mgr)
{
    unsigned i;

    for (i = 0; i < 32u; i++) {
        unsigned changed = nx_manager_poll(mgr, 0);
        if (changed == 0u && nx_manager_job_count(mgr) == 0u) {
            return;
        }
    }
    NX_CHECK_INT(nx_manager_job_count(mgr), 0u);
}

static void init_unit(nx_unit *unit, const char *name)
{
    nx_unit_init(unit);
    (void)snprintf(unit->name, sizeof(unit->name), "%s", name);
}

static void add_requires(nx_unit *unit, const char *name, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        (void)snprintf(unit->requires[i], NX_UNIT_NAME_MAX, "%s", name);
    }
    unit->requires_count = count;
}

static void check_state(nx_manager *mgr, const nx_unit *unit, nx_service_state want)
{
    NX_CHECK_INT(nx_manager_state(mgr, unit->name), want);
    NX_CHECK_INT(nx_manager_job_count(mgr), 0u);
}

static void nx_test_stop_then_start_last_wins(void)
{
    nx_manager mgr;
    nx_unit unit;
    nx_unit_diag diag;

    nx_manager_init(&mgr);
    init_unit(&unit, "scenario-stop-start.target");
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, &unit, 1u, &diag),
                   NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, unit.name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    check_state(&mgr, &unit, NX_SERVICE_RUNNING);

    NX_REQUIRE_INT(nx_manager_stop_async(&mgr, unit.name), NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, unit.name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    check_state(&mgr, &unit, NX_SERVICE_RUNNING);

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    check_state(&mgr, &unit, NX_SERVICE_STOPPED);
}

static void nx_test_start_then_stop_last_wins(void)
{
    nx_manager mgr;
    nx_unit unit;
    nx_unit_diag diag;

    nx_manager_init(&mgr);
    init_unit(&unit, "scenario-start-stop.target");
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, &unit, 1u, &diag),
                   NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, unit.name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    check_state(&mgr, &unit, NX_SERVICE_RUNNING);

    NX_REQUIRE_INT(nx_manager_stop_async(&mgr, unit.name), NX_OK);
    drain_jobs(&mgr);
    check_state(&mgr, &unit, NX_SERVICE_STOPPED);

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    check_state(&mgr, &unit, NX_SERVICE_STOPPED);
}

static void nx_test_restart_then_restart_converges(void)
{
    nx_manager mgr;
    nx_unit unit;
    nx_unit_diag diag;

    nx_manager_init(&mgr);
    init_unit(&unit, "scenario-restart-twice.target");
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, &unit, 1u, &diag),
                   NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, unit.name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    check_state(&mgr, &unit, NX_SERVICE_RUNNING);

    for (unsigned i = 0; i < 2u; i++) {
        NX_REQUIRE_INT(nx_manager_restart_async(&mgr, unit.name), NX_OK);
        drain_jobs(&mgr);
        check_state(&mgr, &unit, NX_SERVICE_RUNNING);
    }

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    check_state(&mgr, &unit, NX_SERVICE_STOPPED);
}

static void nx_test_restart_then_stop_cancels(void)
{
    nx_manager mgr;
    nx_unit unit;
    nx_unit_diag diag;
    nx_manager_init(&mgr);
    init_unit(&unit, "scenario-restart-stop.target");
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, &unit, 1u, &diag),
                   NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, unit.name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    check_state(&mgr, &unit, NX_SERVICE_RUNNING);
    NX_REQUIRE_INT(nx_manager_restart_async(&mgr, unit.name), NX_OK);
    NX_REQUIRE_INT(nx_manager_stop_async(&mgr, unit.name), NX_OK);
    drain_jobs(&mgr);
    check_state(&mgr, &unit, NX_SERVICE_STOPPED);

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    check_state(&mgr, &unit, NX_SERVICE_STOPPED);
}

static void nx_test_restart_then_shutdown_cleans(void)
{
    nx_manager mgr;
    nx_unit unit;
    nx_unit_diag diag;

    nx_manager_init(&mgr);
    init_unit(&unit, "scenario-restart-shutdown.target");
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, &unit, 1u, &diag),
                   NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, unit.name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    check_state(&mgr, &unit, NX_SERVICE_RUNNING);

    NX_REQUIRE_INT(nx_manager_restart_async(&mgr, unit.name), NX_OK);
    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0u);
    check_state(&mgr, &unit, NX_SERVICE_STOPPED);
}

static void nx_test_shared_requires_survives_restart(void)
{
    nx_manager mgr;
    nx_unit units[3];
    nx_unit_diag diag;

    nx_manager_init(&mgr);
    init_unit(&units[0], "scenario-shared-dep.target");
    init_unit(&units[1], "scenario-first.target");
    init_unit(&units[2], "scenario-second.target");
    add_requires(&units[1], units[0].name, 1u);
    add_requires(&units[2], units[0].name, 1u);
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, units, 3u, &diag),
                   NX_OK);

    NX_REQUIRE_INT(nx_manager_start_async(&mgr, units[1].name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, units[2].name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    for (size_t i = 0; i < 3u; i++) {
        check_state(&mgr, &units[i], NX_SERVICE_RUNNING);
    }

    NX_REQUIRE_INT(nx_manager_restart_async(&mgr, units[1].name), NX_OK);
    drain_jobs(&mgr);
    for (size_t i = 0; i < 3u; i++) {
        check_state(&mgr, &units[i], NX_SERVICE_RUNNING);
    }

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
    for (size_t i = 0; i < 3u; i++) {
        check_state(&mgr, &units[i], NX_SERVICE_STOPPED);
    }
}

int main(void)
{
    NX_RUN(nx_test_stop_then_start_last_wins);
    NX_RUN(nx_test_start_then_stop_last_wins);
    NX_RUN(nx_test_restart_then_restart_converges);
    NX_RUN(nx_test_restart_then_stop_cancels);
    NX_RUN(nx_test_restart_then_shutdown_cleans);
    NX_RUN(nx_test_shared_requires_survives_restart);
    return 0;
}
