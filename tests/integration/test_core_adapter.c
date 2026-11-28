/* Integration test: the Service Manager core consumes the real detection
 * module through the default adapter. Invariants must hold on a host, in a
 * container and on constrained sandboxes alike. */
#include "nexora/core/environment.h"
#include "nexora/core/environment_default.h"
#include "nexora/core/policy.h"
#include "harness.h"

static nx_error nx_failing_provider(void *user, nx_core_env_facts *facts)
{
    (void)user;
    (void)facts;
    return NX_ERR_PERMISSION;
}

static void nx_test_real_view(void)
{
    nx_core_env env;
    const nx_core_env_provider *provider = nx_core_env_provider_default();

    NX_CHECK(provider != NULL);
    NX_CHECK_INT(nx_core_env_build(&env, provider), NX_OK);
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_DETECTED);
    NX_CHECK(!nx_core_env_is_stale(&env));
    NX_CHECK_STR(nx_core_env_provider_name(&env), "nexora-detect");

    nx_core_execution execution = nx_core_env_execution(&env);
    NX_CHECK(execution != NX_CORE_EXECUTION_UNKNOWN || nx_core_env_is_partial(&env));
    NX_CHECK(nx_core_env_pid_scope(&env) != NX_CORE_PID_SCOPE_HOST_INIT || nx_core_env_is_host(&env));
    NX_CHECK(nx_core_env_pid_scope(&env) != NX_CORE_PID_SCOPE_NAMESPACE_INIT ||
            nx_core_env_in_container(&env));
    NX_CHECK(nx_core_env_container_type(&env) != NULL);
    NX_CHECK(nx_core_env_runtime(&env) != NULL);
    NX_CHECK(nx_core_env_orchestration(&env) != NULL);

    printf("  core view: execution=%s snapshot=%s pid_scope=%s mode=%s\n",
           nx_core_execution_name(execution),
           nx_status_name(nx_core_env_snapshot_status(&env)),
           nx_core_pid_scope_name(nx_core_env_pid_scope(&env)),
           nx_core_run_mode_name(nx_core_policy_run_mode(&env)));
}

static void nx_test_policy_on_real_view(void)
{
    nx_core_env env;

    NX_CHECK_INT(nx_core_env_build(&env, nx_core_env_provider_default()), NX_OK);
    NX_CHECK_INT(nx_core_policy_run_mode(&env) != NX_CORE_MODE_UNKNOWN, 1);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_PID1_SEMANTICS),
                 NX_CORE_DECISION_DENY);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_SIGNAL_FORWARDING),
                 NX_CORE_DECISION_DENY);
    NX_CHECK_INT(nx_core_policy_decide(&env, NX_CORE_CAPABILITY_NAMESPACE_CONTROL),
                 NX_CORE_DECISION_DENY);
    nx_core_decision supervision =
        nx_core_policy_decide(&env, NX_CORE_CAPABILITY_SERVICE_SUPERVISION);
    NX_CHECK(supervision == NX_CORE_DECISION_ALLOW || supervision == NX_CORE_DECISION_UNSURE);

    nx_core_decision cgroup = nx_core_policy_decide(&env, NX_CORE_CAPABILITY_CGROUP_CONTROL);
    printf("  decisions: supervision=%s cgroup=%s\n", nx_core_decision_name(supervision),
           nx_core_decision_name(cgroup));
}

static void nx_test_failed_provider_is_not_host(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"failing", NULL, nx_failing_provider};

    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_ERR_PERMISSION);
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_INACCESSIBLE);
    NX_CHECK_INT(nx_core_policy_run_mode(&env), NX_CORE_MODE_DEGRADED);
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_real_view);
    NX_RUN(nx_test_policy_on_real_view);
    NX_RUN(nx_test_failed_provider_is_not_host);
    NX_TEST_END();
}
