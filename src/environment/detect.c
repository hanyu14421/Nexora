#include "nexora/environment/detect.h"

#include <stdio.h>
#include <string.h>

static void nx_copy_evidence(nx_evidence_list *dst, const nx_evidence_list *src)
{
    for (size_t i = 0; i < src->count; i++) {
        (void)nx_evidence_add(dst, src->items[i].source, src->items[i].status,
                              src->items[i].confidence, "%s", src->items[i].detail);
    }
}

static void nx_summary_add(nx_evidence_list *summary, const char *module, nx_status status,
                           const char *detail)
{
    (void)nx_evidence_add(summary, module, status, NX_CONFIDENCE_NONE, "%s", detail);
}

nx_error nx_environment_detect(nx_environment *environment, const char *root)
{
    nx_container_signals signals;
    nx_evidence_list raw;

    if (environment == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(environment, 0, sizeof(*environment));
    nx_evidence_init(&environment->summary);
    nx_host_type_info_init(&environment->host);
    nx_evidence_init(&environment->container.evidence);
    nx_evidence_init(&environment->nesting.evidence);
    nx_runtime_info_init(&environment->runtime);
    nx_evidence_init(&environment->namespaces.evidence);
    nx_cgroup_info_init(&environment->cgroup);
    nx_distro_info_init(&environment->distro);
    nx_evidence_init(&environment->architecture.evidence);
    nx_evidence_init(&environment->libc.evidence);
    nx_kernel_info_init(&environment->kernel);
    nx_init_info_init(&environment->init);
    nx_capability_info_init(&environment->capabilities);
    nx_evidence_init(&raw);

    (void)nx_container_signals_collect(root, &signals, &raw);
    nx_copy_evidence(&environment->container.evidence, &raw);
    nx_container_classify(&signals, &environment->container);
    nx_copy_evidence(&environment->nesting.evidence, &raw);
    nx_nesting_classify(&signals, &environment->nesting);
    nx_host_type_classify(&signals, &environment->container, &environment->host);

    (void)nx_cgroup_detect(root, &environment->cgroup);
    (void)nx_runtime_detect(root, &signals, &environment->cgroup, &environment->runtime);
    (void)nx_namespace_detect(root, &environment->namespaces);
    (void)nx_distro_detect(root, &environment->distro);
    (void)nx_architecture_detect(&environment->architecture);
    (void)nx_libc_detect(root, &environment->libc);
    (void)nx_kernel_detect(&environment->kernel);
    (void)nx_init_detect(root, &environment->container, &environment->init);
    (void)nx_capability_detect(root, &environment->capabilities);

    nx_summary_add(&environment->summary, "module/host", environment->host.status,
                   nx_execution_environment_name(environment->host.environment));
    nx_summary_add(&environment->summary, "module/container", environment->container.status,
                   nx_container_type_name(environment->container.type));
    nx_summary_add(&environment->summary, "module/runtime", environment->runtime.runtime_status,
                   nx_container_runtime_name(environment->runtime.runtime));
    nx_summary_add(&environment->summary, "module/orchestration",
                   environment->runtime.orchestration_status,
                   nx_orchestration_name(environment->runtime.orchestration));
    nx_summary_add(&environment->summary, "module/nesting", environment->nesting.status,
                   environment->nesting.nested ? "nested" : "not-nested");
    nx_summary_add(&environment->summary, "module/namespace", environment->namespaces.status,
                   "namespace entries");
    nx_summary_add(&environment->summary, "module/cgroup", environment->cgroup.status,
                   nx_cgroup_version_name(environment->cgroup.version));
    nx_summary_add(&environment->summary, "module/distro", environment->distro.status,
                   environment->distro.id);
    nx_summary_add(&environment->summary, "module/arch", environment->architecture.status,
                   nx_architecture_name(environment->architecture.arch));
    nx_summary_add(&environment->summary, "module/libc", environment->libc.status,
                   nx_libc_type_name(environment->libc.type));
    nx_summary_add(&environment->summary, "module/kernel", environment->kernel.status,
                   environment->kernel.release);
    nx_summary_add(&environment->summary, "module/init", environment->init.status,
                   environment->init.name);
    nx_summary_add(&environment->summary, "module/capabilities", environment->capabilities.status,
                   environment->capabilities.effective);

    environment->partial =
        environment->host.status != NX_STATUS_DETECTED ||
        environment->container.status != NX_STATUS_DETECTED ||
        environment->namespaces.status != NX_STATUS_DETECTED ||
        environment->cgroup.status != NX_STATUS_DETECTED ||
        environment->distro.status != NX_STATUS_DETECTED ||
        environment->capabilities.status != NX_STATUS_DETECTED ||
        environment->kernel.status != NX_STATUS_DETECTED ||
        environment->architecture.status != NX_STATUS_DETECTED;
    nx_summary_add(&environment->summary, "environment/partial",
                   environment->partial ? NX_STATUS_UNKNOWN : NX_STATUS_DETECTED,
                   environment->partial ? "some probes incomplete" : "all core probes answered");
    return NX_OK;
}
