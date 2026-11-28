#include "nexora/core/policy.h"
#include "harness.h"

#include <stdio.h>

static void nx_base_host_facts(nx_core_env_facts *facts)
{
    facts->execution = NX_CORE_EXECUTION_HOST;
    facts->execution_status = NX_STATUS_DETECTED;
    facts->confidence = NX_CONFIDENCE_HIGH;
    facts->partial = false;
    (void)snprintf(facts->container_type, sizeof(facts->container_type), "none");
    facts->container_status = NX_STATUS_NOT_DETECTED;
    facts->pid_scope = NX_CORE_PID_SCOPE_NOT_PID1;
    facts->pid_scope_status = NX_STATUS_DETECTED;
    facts->host_pid1_observable = true;
    facts->namespace_status = NX_STATUS_DETECTED;
    facts->cgroup_status = NX_STATUS_DETECTED;
    facts->capability_status = NX_STATUS_DETECTED;
}

static nx_error nx_provider_host(void *user, nx_core_env_facts *facts)
{
    (void)user;
    nx_base_host_facts(facts);
    return NX_OK;
}

static nx_error nx_provider_container_unsure(void *user, nx_core_env_facts *facts)
{
    (void)user;
    nx_base_host_facts(facts);
    facts->execution = NX_CORE_EXECUTION_CONTAINER;
    facts->partial = true;
    facts->cgroup_status = NX_STATUS_INACCESSIBLE;
    facts->host_pid1_observable = false;
    return NX_OK;
}

static nx_error nx_provider_cgroup_error(void *user, nx_core_env_facts *facts)
{
    (void)user;
    nx_base_host_facts(facts);
    facts->cgroup_status = NX_STATUS_ERROR;
    return NX_OK;
}

static nx_error nx_provider_cgroup_absent(void *user, nx_core_env_facts *facts)
{
    (void)user;
    nx_base_host_facts(facts);
    facts->cgroup_status = NX_STATUS_NOT_DETECTED;
    return NX_OK;
}

static nx_error nx_provider_partial_unknown(void *user, nx_core_env_facts *facts)
{
    (void)user;
    nx_base_host_facts(facts);
    facts->execution = NX_CORE_EXECUTION_UNKNOWN;
    facts->execution_status = NX_STATUS_UNKNOWN;
    facts->partial = true;
    facts->cgroup_status = NX_STATUS_INACCESSIBLE;
    return NX_OK;
}

static nx_error nx_provider_failure(void *user, nx_core_env_facts *facts)
{
    (void)user;
    (void)facts;
    return NX_ERR_IO;
}

static void nx_test_host_mode(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"host", NULL, nx_provider_host};

    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_OK);
    NX_CHECK_INT(nx_core_policy_run_mode(&env), NX_CORE_MODE_HOST_SERVICE_MANAGER);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_SERVICE_SUPERVISION),
                 NX_CORE_DECISION_ALLOW);
    /* Discovery is not proof of create/attach/cleanup capability. */
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_CGROUP_CONTROL),
                 NX_CORE_DECISION_UNSURE);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_PID1_SEMANTICS),
                 NX_CORE_DECISION_DENY);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_SIGNAL_FORWARDING),
                 NX_CORE_DECISION_DENY);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_NAMESPACE_CONTROL),
                 NX_CORE_DECISION_DENY);
}

static void nx_test_container_mode_with_unsure_cgroup(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"container-unsure", NULL, nx_provider_container_unsure};

    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_OK);
    NX_CHECK_INT(nx_core_policy_run_mode(&env), NX_CORE_MODE_CONTAINER_SERVICE_MANAGER);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_SERVICE_SUPERVISION),
                 NX_CORE_DECISION_ALLOW);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_CGROUP_CONTROL),
                 NX_CORE_DECISION_UNSURE);
}

static void nx_test_cgroup_probe_outcomes(void)
{
    nx_core_env env;
    nx_core_env_provider error_provider = {"cg-error", NULL, nx_provider_cgroup_error};
    nx_core_env_provider absent_provider = {"cg-absent", NULL, nx_provider_cgroup_absent};

    NX_CHECK_INT(nx_core_env_build(&env, &error_provider), NX_OK);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_CGROUP_CONTROL),
                 NX_CORE_DECISION_DENY);

    NX_CHECK_INT(nx_core_env_build(&env, &absent_provider), NX_OK);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_CGROUP_CONTROL),
                 NX_CORE_DECISION_DENY);
}

static void nx_test_unknown_mode_is_degraded(void)
{
    nx_core_env env;

    nx_core_env_init(&env);
    NX_CHECK_INT(nx_core_policy_run_mode(&env), NX_CORE_MODE_DEGRADED);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_SERVICE_SUPERVISION),
                 NX_CORE_DECISION_UNSURE);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_CGROUP_CONTROL),
                 NX_CORE_DECISION_UNSURE);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_PID1_SEMANTICS),
                 NX_CORE_DECISION_DENY);
}

static void nx_test_stale_snapshot_is_degraded(void)
{
    nx_core_env env;
    nx_core_env_provider host = {"host", NULL, nx_provider_host};
    nx_core_env_provider failure = {"failure", NULL, nx_provider_failure};

    NX_CHECK_INT(nx_core_env_build(&env, &host), NX_OK);
    NX_CHECK_INT(nx_core_env_refresh(&env, &failure), NX_ERR_IO);
    NX_CHECK_INT(nx_core_policy_run_mode(&env), NX_CORE_MODE_DEGRADED);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_SERVICE_SUPERVISION),
                 NX_CORE_DECISION_UNSURE);
}

static void nx_test_partial_unknown_execution_is_conservative(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"partial", NULL, nx_provider_partial_unknown};

    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_OK);
    /* Sampling completed, but the execution fact itself is unknown: the view
     * must not claim host mode, and capabilities stay conservative. */
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_DETECTED);
    NX_CHECK(nx_core_env_is_partial(&env));
    NX_CHECK_INT(nx_core_policy_run_mode(&env), NX_CORE_MODE_DEGRADED);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_SERVICE_SUPERVISION),
                 NX_CORE_DECISION_UNSURE);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_CGROUP_CONTROL),
                 NX_CORE_DECISION_UNSURE);
}

static void nx_test_pid1_mode_denied(void)
{
    NX_CHECK_INT(nx_core_policy_pid1_mode(), NX_CORE_DECISION_DENY);
    NX_CHECK_STR(nx_core_run_mode_name(NX_CORE_MODE_HOST_SERVICE_MANAGER),
                 "host-service-manager");
    NX_CHECK_STR(nx_core_decision_name(NX_CORE_DECISION_DENY), "deny");
    NX_CHECK_STR(nx_core_capability_name(NX_CORE_CAPABILITY_PID1_SEMANTICS), "pid1-semantics");
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_host_mode);
    NX_RUN(nx_test_container_mode_with_unsure_cgroup);
    NX_RUN(nx_test_cgroup_probe_outcomes);
    NX_RUN(nx_test_unknown_mode_is_degraded);
    NX_RUN(nx_test_stale_snapshot_is_degraded);
    NX_RUN(nx_test_partial_unknown_execution_is_conservative);
    NX_RUN(nx_test_pid1_mode_denied);
    NX_TEST_END();
}
