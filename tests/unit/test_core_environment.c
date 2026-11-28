#include "nexora/core/environment.h"
#include "harness.h"

#include <stdio.h>
#include <string.h>

static nx_error nx_fake_host(void *user, nx_core_env_facts *facts)
{
    (void)user;
    facts->execution = NX_CORE_EXECUTION_HOST;
    facts->execution_status = NX_STATUS_DETECTED;
    facts->confidence = NX_CONFIDENCE_HIGH;
    facts->partial = false;
    (void)snprintf(facts->container_type, sizeof(facts->container_type), "none");
    facts->container_status = NX_STATUS_NOT_DETECTED;
    (void)snprintf(facts->runtime, sizeof(facts->runtime), "none");
    facts->runtime_status = NX_STATUS_NOT_DETECTED;
    (void)snprintf(facts->orchestration, sizeof(facts->orchestration), "none");
    facts->orchestration_status = NX_STATUS_NOT_DETECTED;
    facts->pid_scope = NX_CORE_PID_SCOPE_NOT_PID1;
    facts->pid_scope_status = NX_STATUS_DETECTED;
    facts->host_pid1_observable = true;
    facts->namespace_status = NX_STATUS_DETECTED;
    facts->cgroup_status = NX_STATUS_DETECTED;
    facts->capability_status = NX_STATUS_DETECTED;
    return NX_OK;
}

static nx_error nx_fake_container(void *user, nx_core_env_facts *facts)
{
    (void)user;
    (void)nx_fake_host(user, facts);
    facts->execution = NX_CORE_EXECUTION_CONTAINER;
    facts->confidence = NX_CONFIDENCE_MEDIUM;
    facts->partial = true;
    (void)snprintf(facts->container_type, sizeof(facts->container_type), "docker");
    facts->container_status = NX_STATUS_DETECTED;
    (void)snprintf(facts->runtime, sizeof(facts->runtime), "docker");
    facts->runtime_status = NX_STATUS_DETECTED;
    facts->pid_scope = NX_CORE_PID_SCOPE_NOT_PID1;
    facts->host_pid1_observable = false;
    facts->namespace_status = NX_STATUS_INACCESSIBLE;
    return NX_OK;
}

static nx_error nx_fake_bad_host(void *user, nx_core_env_facts *facts)
{
    (void)user;
    (void)nx_fake_host(user, facts);
    facts->execution_status = NX_STATUS_UNKNOWN;
    return NX_OK;
}

static nx_error nx_fake_contradiction(void *user, nx_core_env_facts *facts)
{
    (void)user;
    (void)nx_fake_host(user, facts);
    facts->pid_scope = NX_CORE_PID_SCOPE_NAMESPACE_INIT;
    facts->pid_scope_status = NX_STATUS_DETECTED;
    facts->host_pid1_observable = false;
    return NX_OK;
}

static nx_error nx_fake_failure(void *user, nx_core_env_facts *facts)
{
    (void)user;
    (void)facts;
    return NX_ERR_IO;
}

static nx_error nx_fake_partial_unknown(void *user, nx_core_env_facts *facts)
{
    (void)user;
    (void)nx_fake_host(user, facts);
    facts->execution = NX_CORE_EXECUTION_UNKNOWN;
    facts->execution_status = NX_STATUS_UNKNOWN;
    facts->container_type[0] = '\0';
    facts->container_status = NX_STATUS_UNKNOWN;
    facts->partial = true;
    return NX_OK;
}

static nx_error nx_fake_invalid_enums(void *user, nx_core_env_facts *facts)
{
    (void)user;
    (void)nx_fake_host(user, facts);
    facts->execution = (nx_core_execution)99;
    facts->pid_scope = (nx_core_pid_scope)77;
    facts->confidence = (nx_confidence)55;
    facts->container_status = (nx_status)88;
    facts->cgroup_status = (nx_status)-3;
    return NX_OK;
}

static void nx_test_default_init_is_unknown(void)
{
    nx_core_env env;

    nx_core_env_init(&env);
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK(!nx_core_env_in_container(&env));
    NX_CHECK_INT(nx_core_env_execution(&env), NX_CORE_EXECUTION_UNKNOWN);
    NX_CHECK_INT(nx_core_env_pid_scope(&env), NX_CORE_PID_SCOPE_UNKNOWN);
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_INACCESSIBLE);
    NX_CHECK_INT(nx_core_env_probe_status(&env, NX_CORE_PROBE_EXECUTION), NX_STATUS_UNKNOWN);
    NX_CHECK_STR(nx_core_env_provider_name(&env), "none");
    NX_CHECK(!nx_core_env_is_stale(&env));
}

static void nx_test_build_without_provider(void)
{
    nx_core_env env;

    nx_core_env_init(&env);
    NX_CHECK_INT(nx_core_env_build(&env, NULL), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_ERROR);
}

static void nx_test_host_snapshot(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"fake-host", NULL, nx_fake_host};

    nx_core_env_init(&env);
    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_OK);
    NX_CHECK(nx_core_env_is_host(&env));
    NX_CHECK(!nx_core_env_in_container(&env));
    NX_CHECK_INT(nx_core_env_execution(&env), NX_CORE_EXECUTION_HOST);
    NX_CHECK_INT(nx_core_env_pid_scope(&env), NX_CORE_PID_SCOPE_NOT_PID1);
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_DETECTED);
    NX_CHECK_STR(nx_core_env_provider_name(&env), "fake-host");
    NX_CHECK_STR(nx_core_env_container_type(&env), "none");
    NX_CHECK(!nx_core_env_is_partial(&env));
    NX_CHECK(!nx_core_env_is_stale(&env));
}

static void nx_test_host_without_detected_status_is_unknown(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"fake-bad", NULL, nx_fake_bad_host};

    nx_core_env_init(&env);
    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_OK);
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_execution(&env), NX_CORE_EXECUTION_UNKNOWN);
    NX_CHECK_INT(nx_core_env_probe_status(&env, NX_CORE_PROBE_EXECUTION), NX_STATUS_UNKNOWN);
}

static void nx_test_contradiction_downgrades(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"fake-contradiction", NULL, nx_fake_contradiction};

    nx_core_env_build(&env, &provider);
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_pid_scope(&env), NX_CORE_PID_SCOPE_UNKNOWN);
}

static void nx_test_container_snapshot(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"fake-container", NULL, nx_fake_container};

    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_OK);
    NX_CHECK(nx_core_env_in_container(&env));
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_STR(nx_core_env_container_type(&env), "docker");
    NX_CHECK_STR(nx_core_env_runtime(&env), "docker");
    NX_CHECK(nx_core_env_is_partial(&env));
    NX_CHECK_INT(nx_core_env_probe_status(&env, NX_CORE_PROBE_NAMESPACE), NX_STATUS_INACCESSIBLE);
    NX_CHECK(!env.facts.host_pid1_observable);
}

static void nx_test_failed_sample_is_not_host(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"fake-failure", NULL, nx_fake_failure};

    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_ERR_IO);
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_execution(&env), NX_CORE_EXECUTION_UNKNOWN);
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_ERROR);
    NX_CHECK_INT(nx_core_env_probe_status(&env, NX_CORE_PROBE_EXECUTION), NX_STATUS_UNKNOWN);
    NX_CHECK(strstr(nx_core_env_reason(&env), "failed") != NULL);
}

static void nx_test_refresh_keeps_stale_without_host_claim(void)
{
    nx_core_env env;
    nx_core_env_provider host = {"fake-host", NULL, nx_fake_host};
    nx_core_env_provider failure = {"fake-failure", NULL, nx_fake_failure};

    NX_CHECK_INT(nx_core_env_build(&env, &host), NX_OK);
    NX_CHECK(nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_refresh(&env, &failure), NX_ERR_IO);
    NX_CHECK(nx_core_env_is_stale(&env));
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_UNKNOWN);
    NX_CHECK_INT(env.facts.execution, NX_CORE_EXECUTION_HOST); /* diagnostics kept */
    NX_CHECK(nx_core_env_refresh(&env, &host) == NX_OK);
    NX_CHECK(!nx_core_env_is_stale(&env));
    NX_CHECK(nx_core_env_is_host(&env));
}

static void nx_test_refresh_before_build(void)
{
    nx_core_env env;
    nx_core_env_provider failure = {"fake-failure", NULL, nx_fake_failure};

    nx_core_env_init(&env);
    NX_CHECK_INT(nx_core_env_refresh(&env, &failure), NX_ERR_IO);
    NX_CHECK(!nx_core_env_is_stale(&env)); /* no successful sample existed */
    NX_CHECK(!nx_core_env_has_sample(&env));
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK(nx_core_env_snapshot_status(&env) == NX_STATUS_ERROR);
}

static void nx_test_failed_build_then_failed_refresh_stays_non_stale(void)
{
    nx_core_env env;
    nx_core_env_provider failure = {"fake-failure", NULL, nx_fake_failure};

    NX_CHECK_INT(nx_core_env_build(&env, &failure), NX_ERR_IO);
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_ERROR);
    NX_CHECK_INT(nx_core_env_refresh(&env, &failure), NX_ERR_IO);
    NX_CHECK(!nx_core_env_is_stale(&env));
    NX_CHECK(!nx_core_env_has_sample(&env));
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_ERROR);
}

static void nx_test_refresh_with_invalid_provider_keeps_state(void)
{
    nx_core_env env;
    nx_core_env_provider host = {"fake-host", NULL, nx_fake_host};
    nx_core_env_provider no_callback = {"fake-no-callback", NULL, NULL};

    nx_core_env_init(&env);
    NX_CHECK_INT(nx_core_env_refresh(&env, NULL), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(!nx_core_env_is_stale(&env));
    NX_CHECK(nx_core_env_snapshot_status(&env) == NX_STATUS_INACCESSIBLE);

    NX_CHECK_INT(nx_core_env_build(&env, &host), NX_OK);
    NX_CHECK_INT(nx_core_env_refresh(&env, &no_callback), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(!nx_core_env_is_stale(&env)); /* prior sample still fresh */
    NX_CHECK(nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_DETECTED);
}

static void nx_test_build_without_sample_callback(void)
{
    nx_core_env env;
    nx_core_env_provider no_callback = {NULL, NULL, NULL};

    NX_CHECK_INT(nx_core_env_build(&env, &no_callback), NX_ERR_INVALID_ARGUMENT);
    NX_CHECK(!nx_core_env_is_stale(&env));
    NX_CHECK(!nx_core_env_has_sample(&env));
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_ERROR);
    NX_CHECK(strstr(nx_core_env_reason(&env), "sample callback") != NULL);
}

static void nx_test_provider_without_name(void)
{
    nx_core_env env;
    nx_core_env_provider unnamed = {NULL, NULL, nx_fake_host};

    NX_CHECK_INT(nx_core_env_build(&env, &unnamed), NX_OK);
    NX_CHECK(nx_core_env_is_host(&env));
    NX_CHECK_STR(nx_core_env_provider_name(&env), "none");
}

static void nx_test_invalid_enum_values_are_normalized(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"fake-invalid", NULL, nx_fake_invalid_enums};

    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_OK);
    NX_CHECK(!nx_core_env_is_host(&env));
    NX_CHECK_INT(nx_core_env_execution(&env), NX_CORE_EXECUTION_UNKNOWN);
    NX_CHECK_INT(nx_core_env_pid_scope(&env), NX_CORE_PID_SCOPE_UNKNOWN);
    NX_CHECK_INT(env.facts.confidence, NX_CONFIDENCE_NONE);
    NX_CHECK_INT(nx_core_env_probe_status(&env, NX_CORE_PROBE_CONTAINER), NX_STATUS_ERROR);
    NX_CHECK_INT(nx_core_env_probe_status(&env, NX_CORE_PROBE_CGROUP), NX_STATUS_ERROR);
}

static void nx_test_partial_sample_with_unknown_execution(void)
{
    nx_core_env env;
    nx_core_env_provider provider = {"fake-partial", NULL, nx_fake_partial_unknown};

    NX_CHECK_INT(nx_core_env_build(&env, &provider), NX_OK);
    NX_CHECK_INT(nx_core_env_snapshot_status(&env), NX_STATUS_DETECTED);
    NX_CHECK(nx_core_env_is_partial(&env));
    NX_CHECK_INT(nx_core_env_execution(&env), NX_CORE_EXECUTION_UNKNOWN);
    NX_CHECK(!nx_core_env_is_host(&env));
}

static void nx_test_stale_probe_is_not_current(void)
{
    nx_core_env env;
    nx_core_env_provider host = {"fake-host", NULL, nx_fake_host};
    nx_core_env_provider failure = {"fake-failure", NULL, nx_fake_failure};

    NX_CHECK_INT(nx_core_env_build(&env, &host), NX_OK);
    NX_CHECK_INT(nx_core_env_refresh(&env, &failure), NX_ERR_IO);

    /* Safe accessor must not hand stale DETECTED results to policy. */
    NX_CHECK_INT(nx_core_env_probe_status(&env, NX_CORE_PROBE_CGROUP), NX_STATUS_UNKNOWN);
    NX_CHECK_INT(nx_core_env_probe_status(&env, NX_CORE_PROBE_EXECUTION), NX_STATUS_UNKNOWN);
    /* Diagnostic accessor still exposes the last accepted sample. */
    NX_CHECK_INT(nx_core_env_probe_status_raw(&env, NX_CORE_PROBE_CGROUP), NX_STATUS_DETECTED);
    NX_CHECK_INT(nx_core_env_probe_status_raw(&env, NX_CORE_PROBE_EXECUTION), NX_STATUS_DETECTED);
    NX_CHECK_STR(nx_core_env_container_type(&env), "unknown");
}

int main(void)
{
    NX_TEST_BEGIN();
    NX_RUN(nx_test_default_init_is_unknown);
    NX_RUN(nx_test_build_without_provider);
    NX_RUN(nx_test_host_snapshot);
    NX_RUN(nx_test_host_without_detected_status_is_unknown);
    NX_RUN(nx_test_contradiction_downgrades);
    NX_RUN(nx_test_container_snapshot);
    NX_RUN(nx_test_failed_sample_is_not_host);
    NX_RUN(nx_test_refresh_keeps_stale_without_host_claim);
    NX_RUN(nx_test_refresh_before_build);
    NX_RUN(nx_test_failed_build_then_failed_refresh_stays_non_stale);
    NX_RUN(nx_test_refresh_with_invalid_provider_keeps_state);
    NX_RUN(nx_test_build_without_sample_callback);
    NX_RUN(nx_test_provider_without_name);
    NX_RUN(nx_test_invalid_enum_values_are_normalized);
    NX_RUN(nx_test_partial_sample_with_unknown_execution);
    NX_RUN(nx_test_stale_probe_is_not_current);
    NX_TEST_END();
}
