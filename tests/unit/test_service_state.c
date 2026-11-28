#include "harness.h"
#include "nexora/service/state.h"

static void nx_test_legal_path(void)
{
    NX_CHECK(nx_service_transition_allowed(NX_SERVICE_STOPPED, NX_SERVICE_STARTING));
    NX_CHECK(nx_service_transition_allowed(NX_SERVICE_STARTING, NX_SERVICE_RUNNING));
    NX_CHECK(nx_service_transition_allowed(NX_SERVICE_RUNNING, NX_SERVICE_STOPPING));
    NX_CHECK(nx_service_transition_allowed(NX_SERVICE_STOPPING, NX_SERVICE_STOPPED));
    NX_CHECK(nx_service_transition_allowed(NX_SERVICE_RUNNING, NX_SERVICE_FAILED));
    NX_CHECK(nx_service_transition_allowed(NX_SERVICE_FAILED, NX_SERVICE_STARTING));
    NX_CHECK(nx_service_transition_allowed(NX_SERVICE_STOPPED, NX_SERVICE_FAILED));
}

static void nx_test_illegal_transitions(void)
{
    NX_CHECK(!nx_service_transition_allowed(NX_SERVICE_RUNNING, NX_SERVICE_STARTING));
    NX_CHECK(nx_service_transition_allowed(NX_SERVICE_RUNNING, NX_SERVICE_STOPPED));
    NX_CHECK(!nx_service_transition_allowed(NX_SERVICE_STOPPING, NX_SERVICE_RUNNING));
    NX_CHECK(!nx_service_transition_allowed(NX_SERVICE_STOPPED, NX_SERVICE_RUNNING));
    NX_CHECK(!nx_service_transition_allowed(NX_SERVICE_STARTING, NX_SERVICE_STARTING));
    NX_CHECK(!nx_service_transition_allowed(NX_SERVICE_FAILED, NX_SERVICE_RUNNING));
}

static void nx_test_names_and_activity(void)
{
    NX_CHECK_STR(nx_service_state_name(NX_SERVICE_STOPPED), "stopped");
    NX_CHECK_STR(nx_service_state_name(NX_SERVICE_RUNNING), "running");
    NX_CHECK_STR(nx_service_state_name(NX_SERVICE_STOPPING), "stopping");
    NX_CHECK_STR(nx_service_state_name(NX_SERVICE_FAILED), "failed");
    NX_CHECK(nx_service_state_is_active(NX_SERVICE_RUNNING));
    NX_CHECK(nx_service_state_is_active(NX_SERVICE_STOPPING));
    NX_CHECK(!nx_service_state_is_active(NX_SERVICE_STOPPED));
    NX_CHECK(!nx_service_state_is_active(NX_SERVICE_FAILED));
}

static void nx_test_target_state(void)
{
    nx_lifecycle life;

    NX_CHECK_STR(nx_service_target_name(NX_TARGET_STARTED), "started");
    NX_CHECK_STR(nx_service_target_name(NX_TARGET_STOPPED), "stopped");
    nx_lifecycle_init(&life, NX_SERVICE_STOPPED, 10, "loaded");
    NX_CHECK_INT(nx_lifecycle_target(&life), NX_TARGET_STOPPED);
    nx_lifecycle_set_target(&life, NX_TARGET_STARTED);
    NX_CHECK_INT(nx_lifecycle_target(&life), NX_TARGET_STARTED);
    NX_CHECK(nx_lifecycle_transition(&life, NX_SERVICE_STARTING, 20, "starting"));
    NX_CHECK_INT(nx_lifecycle_target(&life), NX_TARGET_STARTED);
    nx_lifecycle_set_target(&life, NX_TARGET_STOPPED);
    NX_CHECK_INT(nx_lifecycle_target(&life), NX_TARGET_STOPPED);
    NX_CHECK(nx_lifecycle_transition(&life, NX_SERVICE_RUNNING, 30, "running"));
    /* The opposite request survives the in-flight transition. */
    NX_CHECK_INT(nx_lifecycle_target(&life), NX_TARGET_STOPPED);
}

static void nx_test_lifecycle_engine(void)
{
    nx_lifecycle life;
    char reason[NX_LIFECYCLE_REASON_MAX];

    nx_lifecycle_init(&life, NX_SERVICE_STOPPED, 100, "loaded");
    NX_CHECK_INT(nx_lifecycle_state(&life), NX_SERVICE_STOPPED);
    NX_CHECK_INT(nx_lifecycle_since(&life), 100);
    NX_CHECK(nx_lifecycle_reason(&life, reason, sizeof(reason)));
    NX_CHECK_STR(reason, "loaded");

    NX_CHECK(nx_lifecycle_transition(&life, NX_SERVICE_STARTING, 200, "starting"));
    NX_CHECK_INT(nx_lifecycle_state(&life), NX_SERVICE_STARTING);
    NX_CHECK_INT(nx_lifecycle_since(&life), 200);
    NX_CHECK(nx_lifecycle_reason(&life, reason, sizeof(reason)));
    NX_CHECK_STR(reason, "starting");

    NX_CHECK(nx_lifecycle_transition(&life, NX_SERVICE_RUNNING, 300, "running"));
    NX_CHECK_INT(nx_lifecycle_state(&life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_lifecycle_since(&life), 300);

    NX_CHECK(!nx_lifecycle_transition(&life, NX_SERVICE_STARTING, 400, "illegal"));
    NX_CHECK_INT(nx_lifecycle_state(&life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_lifecycle_since(&life), 300);
    NX_CHECK(nx_lifecycle_reason(&life, reason, sizeof(reason)));
    NX_CHECK_STR(reason, "running");

    nx_lifecycle_note(&life, "note only");
    NX_CHECK(nx_lifecycle_reason(&life, reason, sizeof(reason)));
    NX_CHECK_STR(reason, "note only");
    NX_CHECK_INT(nx_lifecycle_state(&life), NX_SERVICE_RUNNING);
    NX_CHECK_INT(nx_lifecycle_since(&life), 300);

    NX_CHECK(nx_lifecycle_transition(&life, NX_SERVICE_FAILED, 500, "failed"));
    NX_CHECK(nx_lifecycle_transition(&life, NX_SERVICE_STOPPING, 600, "teardown"));
    NX_CHECK(nx_lifecycle_transition(&life, NX_SERVICE_STOPPED, 700, "stopped"));
    NX_CHECK(nx_lifecycle_is(&life, NX_SERVICE_STOPPED));
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_legal_path);
    NX_RUN(nx_test_illegal_transitions);
    NX_RUN(nx_test_names_and_activity);
    NX_RUN(nx_test_target_state);
    NX_RUN(nx_test_lifecycle_engine);
    NX_TEST_END();
}
