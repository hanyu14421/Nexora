#include "harness.h"

#include <stdio.h>
#include <string.h>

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

static void nx_test_start_after_queued_stop_wins(void)
{
    nx_manager mgr;
    nx_unit target;
    nx_unit_diag diag;

    nx_manager_init(&mgr);
    nx_unit_init(&target);
    (void)snprintf(target.name, sizeof(target.name), "job-order.target");
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, &target, 1u, &diag),
                   NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, target.name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_state(&mgr, target.name), NX_SERVICE_RUNNING);

    /* Queue a stop while the unit is still RUNNING, then queue a start before
     * the stop job has stepped. The last request must win. */
    NX_REQUIRE_INT(nx_manager_stop_async(&mgr, target.name), NX_OK);
    NX_REQUIRE_INT(nx_manager_start_async(&mgr, target.name, NX_ACTIVATION_EXPLICIT),
                   NX_OK);
    drain_jobs(&mgr);
    NX_CHECK_INT(nx_manager_state(&mgr, target.name), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_manager_job_count(&mgr), 0u);

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

static void nx_test_restart_keeps_required_dependency(void)
{
    nx_manager mgr;
    nx_unit units[3];
    nx_unit_diag diag;

    nx_manager_init(&mgr);
    for (size_t i = 0; i < 3u; i++) {
        nx_unit_init(&units[i]);
    }
    (void)snprintf(units[0].name, sizeof(units[0].name), "restart-mid.target");
    (void)snprintf(units[1].name, sizeof(units[1].name), "restart-top.target");
    (void)snprintf(units[2].name, sizeof(units[2].name), "restart-base.target");
    for (size_t j = 0; j < 4u; j++) {
        (void)snprintf(units[0].requires[j], NX_UNIT_NAME_MAX, "%s", units[2].name);
        (void)snprintf(units[1].requires[j], NX_UNIT_NAME_MAX, "%s", units[0].name);
    }
    units[0].requires_count = 4u;
    units[1].requires_count = 4u;
    NX_REQUIRE_INT(nx_manager_register_prepared_templates(&mgr, units, 3u, &diag),
                   NX_OK);

    /* The fuzz reproducer starts the whole tree through a restart of the top
     * unit, then restarts the middle unit. Restarting mid must not release
     * base out from under the restarted unit. */
    NX_REQUIRE_INT(nx_manager_restart_async(&mgr, units[1].name), NX_OK);
    drain_jobs(&mgr);
    for (size_t i = 0; i < 3u; i++) {
        NX_CHECK_INT(nx_manager_state(&mgr, units[i].name), NX_SERVICE_RUNNING);
    }

    NX_REQUIRE_INT(nx_manager_restart_async(&mgr, units[0].name), NX_OK);
    drain_jobs(&mgr);
    for (size_t i = 0; i < 3u; i++) {
        NX_CHECK_INT(nx_manager_state(&mgr, units[i].name), NX_SERVICE_RUNNING);
    }

    NX_CHECK_INT(nx_manager_shutdown(&mgr), NX_OK);
}

int main(void)
{
    NX_RUN(nx_test_start_after_queued_stop_wins);
    NX_RUN(nx_test_restart_keeps_required_dependency);
    return 0;
}
