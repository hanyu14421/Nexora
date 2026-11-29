/* nx-core-view: what the Service Manager core sees.
 *
 * Builds one environment snapshot through the default adapter and prints the
 * resulting core view, run mode and capability decisions. It never starts,
 * stops or reconfigures anything. */
#include "frontends.h"
#include <stdio.h>
#include <string.h>

#include "nexora/core/environment.h"
#include "nexora/core/environment_default.h"
#include "nexora/core/policy.h"

static void nx_print_capabilities(const nx_core_env *env)
{
    for (int cap = 0; cap < (int)NX_CORE_CAPABILITY_COUNT; cap++) {
        printf("  %-20s %s\n", nx_core_capability_name((nx_core_capability)cap),
               nx_core_decision_name(nx_core_policy_decide(env, (nx_core_capability)cap)));
    }
}

int nx_core_view_cli(int argc, char **argv)
{
    nx_core_env env;
    const nx_core_env_provider *provider;
    nx_error err;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("usage: nx-core-view\n");
            return 0;
        }
        fprintf(stderr, "nx-core-view: unknown argument %s\n", argv[i]);
        return 2;
    }

    nx_core_env_init(&env);
    provider = nx_core_env_provider_default();
    err = nx_core_env_build(&env, provider);

    printf("provider            : %s\n", nx_core_env_provider_name(&env));
    printf("snapshot            : %s%s (%s)\n",
           nx_status_name(nx_core_env_snapshot_status(&env)),
           nx_core_env_is_stale(&env) ? " (stale)" : "", nx_core_env_reason(&env));
    printf("execution           : %s (%s)\n",
           nx_core_execution_name(nx_core_env_execution(&env)),
           nx_status_name(nx_core_env_probe_status(&env, NX_CORE_PROBE_EXECUTION)));
    printf("container type      : %s (%s)\n", nx_core_env_container_type(&env),
           nx_status_name(nx_core_env_probe_status(&env, NX_CORE_PROBE_CONTAINER)));
    printf("runtime             : %s (%s)\n", nx_core_env_runtime(&env),
           nx_status_name(nx_core_env_probe_status(&env, NX_CORE_PROBE_RUNTIME)));
    printf("orchestration       : %s\n", nx_core_env_orchestration(&env));
    printf("pid scope           : %s (%s, host_pid1_observable=%s)\n",
           nx_core_pid_scope_name(nx_core_env_pid_scope(&env)),
           nx_status_name(nx_core_env_probe_status(&env, NX_CORE_PROBE_PID_SCOPE)),
           env.facts.host_pid1_observable ? "yes" : "no");
    printf("namespace probe     : %s\n",
           nx_status_name(nx_core_env_probe_status(&env, NX_CORE_PROBE_NAMESPACE)));
    printf("cgroup probe        : %s\n",
           nx_status_name(nx_core_env_probe_status(&env, NX_CORE_PROBE_CGROUP)));
    printf("capabilities probe  : %s\n",
           nx_status_name(nx_core_env_probe_status(&env, NX_CORE_PROBE_CAPABILITIES)));
    printf("partial             : %s\n", nx_core_env_is_partial(&env) ? "yes" : "no");
    printf("run mode            : %s\n", nx_core_run_mode_name(nx_core_policy_run_mode(&env)));
    printf("capabilities:\n");
    nx_print_capabilities(&env);

    /* A provider failure is reported but is not fatal for the service
     * manager: the view stays Unknown and the core keeps running. */
    if (err != NX_OK && nx_core_env_snapshot_status(&env) == NX_STATUS_DETECTED) {
        fprintf(stderr, "nx-core-view: unexpected snapshot state\n");
        return 1;
    }
    return 0;
}

#ifdef NX_FRONTEND_STANDALONE
int main(int argc, char **argv)
{
    return nx_core_view_cli(argc, argv);
}
#endif
