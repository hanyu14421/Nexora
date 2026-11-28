#include "nexora/environment/host-type.h"

#include <stdio.h>
#include <string.h>

void nx_host_type_info_init(nx_host_type_info *info)
{
    if (info == NULL) {
        return;
    }
    memset(info, 0, sizeof(*info));
    info->environment = NX_EXECUTION_UNKNOWN;
    info->status = NX_STATUS_UNKNOWN;
    info->confidence = NX_CONFIDENCE_NONE;
    nx_evidence_init(&info->evidence);
}

void nx_host_type_classify(const nx_container_signals *signals, const nx_container_info *container,
                           nx_host_type_info *info)
{
    bool host_traits;
    char missing[160];

    if (signals == NULL || container == NULL || info == NULL) {
        return;
    }

    if (container->status == NX_STATUS_DETECTED) {
        info->environment = NX_EXECUTION_CONTAINER;
        info->status = NX_STATUS_DETECTED;
        info->confidence = container->confidence;
        (void)nx_evidence_add(&info->evidence, "host/execution", NX_STATUS_DETECTED,
                              info->confidence, "container confirmed, type=%s",
                              nx_container_type_name(container->type));
        return;
    }

    if (container->status != NX_STATUS_NOT_DETECTED || container->type != NX_CONTAINER_NONE ||
        container->suspected) {
        info->environment = NX_EXECUTION_UNKNOWN;
        info->status = NX_STATUS_UNKNOWN;
        info->confidence = NX_CONFIDENCE_NONE;
        (void)nx_evidence_add(&info->evidence, "host/execution", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE,
                              "container state not conclusively negative (%s), host cannot be claimed",
                              nx_status_name(container->status));
        return;
    }

    /* Container evidence is negative; now require positively observable host
     * traits before answering Host / Non-container. */
    missing[0] = '\0';
    host_traits = true;
    if (signals->proc1_status == NX_STATUS_INACCESSIBLE) {
        host_traits = false;
        (void)snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s",
                       " pid1-unreadable");
    }
    if (signals->pid1_environ_status == NX_STATUS_INACCESSIBLE ||
        signals->pid1_environ_status == NX_STATUS_ERROR ||
        signals->pid1_environ_status == NX_STATUS_UNKNOWN) {
        host_traits = false;
        (void)snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s",
                       " pid1-environ-unknown");
    }
    if (signals->pid_ns_status != NX_STATUS_DETECTED || !signals->pid_ns_is_init) {
        host_traits = false;
        (void)snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s",
                       " pid-ns-not-proven-initial");
    } else if (signals->self_nspid_depth > 1) {
        host_traits = false;
        (void)snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s",
                       " pid-ns-conflict");
    }
    if (signals->cgroup_scope_depth != 0) {
        host_traits = false;
        (void)snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s",
                       " cgroup-scoped");
    }
    if (signals->overlay_root || signals->overlay_over_container_storage) {
        host_traits = false;
        (void)snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s",
                       " overlay-root");
    }
    if (signals->virtiofs_root) {
        host_traits = false;
        (void)snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s",
                       " virtualized-root");
    }
    if (signals->container_init_process) {
        host_traits = false;
        (void)snprintf(missing + strlen(missing), sizeof(missing) - strlen(missing), "%s",
                       " container-supervisor-as-pid1");
    }

    if (host_traits) {
        info->environment = NX_EXECUTION_HOST;
        info->status = NX_STATUS_DETECTED;
        info->confidence = signals->known_host_init ? NX_CONFIDENCE_HIGH : NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&info->evidence, "host/execution", NX_STATUS_DETECTED,
                              info->confidence,
                              "no container evidence and all host traits observable%s",
                              signals->known_host_init ? ", pid1 is a system init" : "");
        return;
    }

    info->environment = NX_EXECUTION_UNKNOWN;
    info->status = NX_STATUS_UNKNOWN;
    info->confidence = NX_CONFIDENCE_NONE;
    (void)nx_evidence_add(&info->evidence, "host/execution", NX_STATUS_UNKNOWN,
                          NX_CONFIDENCE_NONE,
                          "negative container result but host traits unobservable:%s",
                          missing[0] != '\0' ? missing : " unspecified");
}

nx_error nx_host_type_detect(const char *root, nx_host_type_info *info)
{
    nx_container_info container;
    nx_container_signals signals;
    nx_evidence_list raw;
    nx_error err;

    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_host_type_info_init(info);
    memset(&container, 0, sizeof(container));
    nx_evidence_init(&container.evidence);
    nx_evidence_init(&raw);

    err = nx_container_signals_collect(root, &signals, &raw);
    if (err != NX_OK) {
        info->status = NX_STATUS_ERROR;
        return err;
    }
    for (size_t i = 0; i < raw.count; i++) {
        (void)nx_evidence_add(&container.evidence, raw.items[i].source, raw.items[i].status,
                              raw.items[i].confidence, "%s", raw.items[i].detail);
    }
    nx_container_classify(&signals, &container);
    for (size_t i = 0; i < container.evidence.count; i++) {
        (void)nx_evidence_add(&info->evidence, container.evidence.items[i].source,
                              container.evidence.items[i].status,
                              container.evidence.items[i].confidence, "%s",
                              container.evidence.items[i].detail);
    }
    nx_host_type_classify(&signals, &container, info);
    return NX_OK;
}
