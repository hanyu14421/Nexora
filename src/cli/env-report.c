/* nx-envinfo: human readable dump of one environment snapshot.
 *
 * This is a diagnostic front end. It only reads; it never changes host state
 * and exits with 0 even when the answer is Unknown, because Unknown is a
 * valid, honest result rather than a failure. */
#include "frontends.h"
#include <stdio.h>
#include <string.h>

#include "nexora/environment/detect.h"
#include "nexora/pid1/environment.h"

static void nx_print_evidence(const char *label, const nx_evidence_list *list)
{
    printf("  %s evidence (%zu):\n", label, list->count);
    for (size_t i = 0; i < list->count; i++) {
        printf("    [%s] %s: %s (%s)\n", nx_status_name(list->items[i].status),
               list->items[i].source, list->items[i].detail,
               nx_confidence_name(list->items[i].confidence));
    }
}

static void nx_print_environment(const nx_environment *env)
{
    printf("execution environment : %s (%s, confidence=%s)\n",
           nx_execution_environment_name(env->host.environment),
           nx_status_name(env->host.status), nx_confidence_name(env->host.confidence));
    printf("container type        : %s (%s, suspected=%s, confidence=%s)\n",
           nx_container_type_name(env->container.type), nx_status_name(env->container.status),
           env->container.suspected ? "yes" : "no",
           nx_confidence_name(env->container.confidence));
    printf("container runtime     : %s (%s, confidence=%s)\n",
           nx_container_runtime_name(env->runtime.runtime),
           nx_status_name(env->runtime.runtime_status),
           nx_confidence_name(env->runtime.runtime_confidence));
    printf("orchestration         : %s (%s)\n", nx_orchestration_name(env->runtime.orchestration),
           nx_status_name(env->runtime.orchestration_status));
    printf("nesting               : %s (nested=%s, observed_depth=%d, depth_known=%s)\n",
           nx_status_name(env->nesting.status), env->nesting.nested ? "yes" : "no",
           env->nesting.observed_depth, env->nesting.depth_known ? "yes" : "no");
    printf("namespaces            : %s (readable=%zu, nspid_depth=%d, pid_isolated=%s)\n",
           nx_status_name(env->namespaces.status), env->namespaces.readable,
           env->namespaces.self_nspid_depth, env->namespaces.pid_isolated ? "yes" : "no");
    printf("cgroup                : %s (path=%s, controllers=%zu)\n",
           nx_cgroup_version_name(env->cgroup.version), env->cgroup.self_path,
           env->cgroup.controller_count);
    printf("distro                : %s (%s %s %s, source=%s)\n", env->distro.id,
           env->distro.name, env->distro.version_id, env->distro.version_codename,
           env->distro.source);
    printf("architecture          : %s (machine=%s, bits=%u)\n",
           nx_architecture_name(env->architecture.arch), env->architecture.machine,
           env->architecture.bits);
    printf("libc                  : %s (%s)\n", nx_libc_type_name(env->libc.type),
           env->libc.version);
    printf("kernel                : %s (%u.%u.%u parsed=%s)\n", env->kernel.release,
           env->kernel.major, env->kernel.minor, env->kernel.patch,
           env->kernel.parsed_version ? "yes" : "no");
    printf("init                  : %s (%s, host_init=%s, container_agent=%s)\n",
           env->init.name[0] != '\0' ? env->init.name : "unknown",
           nx_status_name(env->init.status), env->init.is_host_init ? "yes" : "no",
           env->init.is_container_agent ? "yes" : "no");
    printf("identity              : uid=%u euid=%u gid=%u egid=%u\n", env->capabilities.uid,
           env->capabilities.euid, env->capabilities.gid, env->capabilities.egid);
    printf("capabilities effective: %s", env->capabilities.effective[0] != '\0'
                                            ? env->capabilities.effective
                                            : "unknown");
    if (env->capabilities.name_count > 0) {
        printf(" [%zu shown]", env->capabilities.name_count);
        for (size_t i = 0; i < env->capabilities.name_count; i++) {
            printf(" %s", env->capabilities.names[i]);
        }
    }
    printf("\npartial               : %s\n", env->partial ? "yes" : "no");
}

int nx_env_cli(int argc, char **argv)
{
    nx_environment env;
    nx_pid1_identity identity;
    bool show_evidence = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--evidence") == 0) {
            show_evidence = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("usage: nx-envinfo [--evidence]\n");
            return 0;
        } else {
            fprintf(stderr, "nx-envinfo: unknown argument %s\n", argv[i]);
            return 2;
        }
    }

    if (nx_environment_detect(&env, NULL) != NX_OK) {
        fprintf(stderr, "nx-envinfo: environment detection failed\n");
        return 1;
    }
    nx_print_environment(&env);

    (void)nx_pid1_identity_detect(NULL, &env, &identity);
    printf("pid1 identity         : %s (%s, is_pid1=%s, host_pid1_observable=%s)\n",
           nx_pid_scope_name(identity.scope), nx_status_name(identity.status),
           identity.is_pid1 ? "yes" : "no", identity.host_pid1_observable ? "yes" : "no");

    if (show_evidence) {
        nx_print_evidence("host", &env.host.evidence);
        nx_print_evidence("container", &env.container.evidence);
        nx_print_evidence("nesting", &env.nesting.evidence);
        nx_print_evidence("runtime", &env.runtime.evidence);
        nx_print_evidence("namespace", &env.namespaces.evidence);
        nx_print_evidence("cgroup", &env.cgroup.evidence);
        nx_print_evidence("distro", &env.distro.evidence);
        nx_print_evidence("capabilities", &env.capabilities.evidence);
        nx_print_evidence("pid1", &identity.evidence);
        nx_print_evidence("summary", &env.summary);
    }
    return 0;
}

#ifdef NX_FRONTEND_STANDALONE
int main(int argc, char **argv)
{
    return nx_env_cli(argc, argv);
}
#endif
