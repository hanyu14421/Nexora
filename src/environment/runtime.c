#include "nexora/environment/runtime.h"

#include <stdio.h>
#include <string.h>

#include "nexora/common/io.h"

void nx_runtime_info_init(nx_runtime_info *info)
{
    if (info == NULL) {
        return;
    }
    memset(info, 0, sizeof(*info));
    info->runtime = NX_RUNTIME_UNKNOWN;
    info->runtime_status = NX_STATUS_UNKNOWN;
    info->runtime_confidence = NX_CONFIDENCE_NONE;
    info->orchestration = NX_ORCHESTRATION_UNKNOWN;
    info->orchestration_status = NX_STATUS_UNKNOWN;
    nx_evidence_init(&info->evidence);
}

static bool nx_component_prefix(const char *component, size_t len, const char *prefix)
{
    size_t prefix_len = strlen(prefix);

    if (len < prefix_len || memcmp(component, prefix, prefix_len) != 0) {
        return false;
    }
    return len == prefix_len || component[prefix_len] == '-' || component[prefix_len] == '.';
}

static nx_container_runtime nx_runtime_from_cgroup_path(const char *path)
{
    const char *p;

    if (path == NULL || path[0] == '\0') {
        return NX_RUNTIME_NONE;
    }
    p = path;
    while (*p != '\0') {
        const char *end;
        size_t len;

        while (*p == '/') {
            p++;
        }
        end = p;
        while (*end != '\0' && *end != '/') {
            end++;
        }
        len = (size_t)(end - p);
        if (nx_component_prefix(p, len, "libpod")) {
            return NX_RUNTIME_PODMAN;
        }
        if (nx_component_prefix(p, len, "cri-containerd")) {
            return NX_RUNTIME_CONTAINERD;
        }
        if (nx_component_prefix(p, len, "docker")) {
            return NX_RUNTIME_DOCKER;
        }
        if (nx_component_prefix(p, len, "containerd")) {
            return NX_RUNTIME_CONTAINERD;
        }
        if (nx_component_prefix(p, len, "crio") || nx_component_prefix(p, len, "cri-o")) {
            return NX_RUNTIME_CRIO;
        }
        if (nx_component_prefix(p, len, "lxc") || nx_component_prefix(p, len, "lxc.payload")) {
            return NX_RUNTIME_LXC;
        }
        if (nx_component_prefix(p, len, "nspawn") || nx_component_prefix(p, len, "systemd-nspawn")) {
            return NX_RUNTIME_SYSTEMD_NSPAWN;
        }
        if (nx_component_prefix(p, len, "kubepods")) {
            return NX_RUNTIME_UNKNOWN;
        }
        p = end;
    }
    return NX_RUNTIME_NONE;
}

static nx_container_runtime nx_runtime_from_membership(const nx_cgroup_info *cgroup,
                                                       const char **matched_path)
{
    nx_container_runtime runtime;
    nx_container_runtime hint = NX_RUNTIME_NONE;
    const char *hint_path = NULL;

    if (cgroup == NULL) {
        return NX_RUNTIME_NONE;
    }
    if (cgroup->self_declares_v2) {
        runtime = nx_runtime_from_cgroup_path(cgroup->self_v2_path);
        if (runtime != NX_RUNTIME_NONE && runtime != NX_RUNTIME_UNKNOWN) {
            *matched_path = cgroup->self_v2_path;
            return runtime;
        }
        if (runtime == NX_RUNTIME_UNKNOWN) {
            hint = runtime;
            hint_path = cgroup->self_v2_path;
        }
    }
    for (size_t i = 0; i < cgroup->v1_self_stored; i++) {
        runtime = nx_runtime_from_cgroup_path(cgroup->v1_self_entries[i].path);
        if (runtime != NX_RUNTIME_NONE && runtime != NX_RUNTIME_UNKNOWN) {
            *matched_path = cgroup->v1_self_entries[i].path;
            return runtime;
        }
        if (runtime == NX_RUNTIME_UNKNOWN && hint == NX_RUNTIME_NONE) {
            hint = runtime;
            hint_path = cgroup->v1_self_entries[i].path;
        }
    }
    runtime = nx_runtime_from_cgroup_path(cgroup->self_path);
    if (runtime != NX_RUNTIME_NONE && runtime != NX_RUNTIME_UNKNOWN) {
        *matched_path = cgroup->self_path;
        return runtime;
    }
    if (runtime == NX_RUNTIME_UNKNOWN && hint == NX_RUNTIME_NONE) {
        hint = runtime;
        hint_path = cgroup->self_path;
    }
    if (hint != NX_RUNTIME_NONE) {
        *matched_path = hint_path;
    }
    return hint;
}

static void nx_detect_orchestration(const char *root, nx_runtime_info *info)
{
    char value[NX_TOKEN_MAX];
    size_t hits = 0;
    size_t readable_probes = 0;
    nx_error env_err;

    env_err = nx_io_lookup_environ(root, "/proc/1/environ", "KUBERNETES_SERVICE_HOST", value,
                                   sizeof(value));
    if (env_err == NX_OK) {
        hits++;
        readable_probes++;
        (void)nx_evidence_add(&info->evidence, "proc/1/environ/KUBERNETES_SERVICE_HOST",
                              NX_STATUS_DETECTED, NX_CONFIDENCE_HIGH, "value=%s", value);
    } else if (env_err == NX_ERR_NOT_FOUND) {
        readable_probes++;
        (void)nx_evidence_add(&info->evidence, "proc/1/environ/KUBERNETES_SERVICE_HOST",
                              NX_STATUS_NOT_DETECTED, NX_CONFIDENCE_MEDIUM, "variable absent");
    } else {
        (void)nx_evidence_add(&info->evidence, "proc/1/environ/KUBERNETES_SERVICE_HOST",
                              nx_status_from_error(env_err), NX_CONFIDENCE_NONE, "%s",
                              nx_error_name(env_err));
    }

    nx_status token_status =
        nx_io_probe_exists(root, "/var/run/secrets/kubernetes.io/serviceaccount/token");
    if (token_status == NX_STATUS_DETECTED) {
        hits++;
        readable_probes++;
        (void)nx_evidence_add(&info->evidence, "kubernetes/serviceaccount", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "service account token mount present");
    } else {
        if (token_status == NX_STATUS_NOT_DETECTED) {
            readable_probes++;
        }
        (void)nx_evidence_add(&info->evidence, "kubernetes/serviceaccount", token_status,
                              token_status == NX_STATUS_NOT_DETECTED ? NX_CONFIDENCE_LOW
                                                                     : NX_CONFIDENCE_NONE,
                              token_status == NX_STATUS_NOT_DETECTED
                                  ? "no service account token mount"
                                  : "service account token mount unreadable");
    }

    if (hits >= 1) {
        info->orchestration = NX_ORCHESTRATION_KUBERNETES;
        info->orchestration_status = NX_STATUS_DETECTED;
        (void)nx_evidence_add(&info->evidence, "orchestration/conclusion", NX_STATUS_DETECTED,
                              (hits >= 2) ? NX_CONFIDENCE_HIGH : NX_CONFIDENCE_MEDIUM,
                              "kubernetes signals=%zu", hits);
    } else if (readable_probes >= 1) {
        info->orchestration = NX_ORCHESTRATION_NONE;
        info->orchestration_status = NX_STATUS_NOT_DETECTED;
        (void)nx_evidence_add(&info->evidence, "orchestration/conclusion",
                              NX_STATUS_NOT_DETECTED, NX_CONFIDENCE_LOW,
                              "no orchestration metadata observed");
    } else {
        info->orchestration = NX_ORCHESTRATION_UNKNOWN;
        info->orchestration_status = NX_STATUS_UNKNOWN;
        (void)nx_evidence_add(&info->evidence, "orchestration/conclusion", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE, "orchestration metadata unreadable");
    }
}

nx_error nx_runtime_detect(const char *root, const nx_container_signals *signals,
                           const nx_cgroup_info *cgroup, nx_runtime_info *info)
{
    nx_container_runtime from_path = NX_RUNTIME_NONE;
    nx_container_runtime from_token = NX_RUNTIME_NONE;
    const char *token = NULL;

    if (signals == NULL || cgroup == NULL || info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_runtime_info_init(info);

    if (signals->pid1_container_env[0] != '\0') {
        token = signals->pid1_container_env;
        (void)nx_evidence_add(&info->evidence, "runtime/token", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "container=%s from pid1 environment", token);
    } else if (signals->systemd_container_value[0] != '\0') {
        token = signals->systemd_container_value;
        (void)nx_evidence_add(&info->evidence, "runtime/token", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM, "container=%s from /run/systemd/container",
                              token);
    }
    if (token != NULL) {
        from_token = nx_container_runtime_from_token(token);
    }
    if (signals->marker_dockerenv && from_token == NX_RUNTIME_NONE) {
        from_token = NX_RUNTIME_DOCKER;
        (void)nx_evidence_add(&info->evidence, "runtime/marker", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_LOW, "/.dockerenv only, needs corroboration");
    }
    if (signals->marker_containerenv && from_token == NX_RUNTIME_NONE) {
        from_token = NX_RUNTIME_PODMAN;
        (void)nx_evidence_add(&info->evidence, "runtime/marker", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_LOW, "/run/.containerenv only, needs corroboration");
    }

    {
        const char *matched_path = NULL;
        from_path = nx_runtime_from_membership(cgroup, &matched_path);
        if (from_path != NX_RUNTIME_NONE) {
            (void)nx_evidence_add(&info->evidence, "runtime/cgroup-path",
                                  from_path == NX_RUNTIME_UNKNOWN ? NX_STATUS_UNKNOWN
                                                                  : NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_LOW, "cgroup component in %s implies %s",
                                  matched_path != NULL ? matched_path : "(membership)",
                                  nx_container_runtime_name(from_path));
        }
    }
    if (signals->overlay_over_container_storage && from_path == NX_RUNTIME_NONE &&
        from_token == NX_RUNTIME_NONE) {
        (void)nx_evidence_add(&info->evidence, "runtime/storage", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_LOW,
                              "container/sandbox storage in overlay lowerdir, runtime unnamed");
    }

    if (from_token != NX_RUNTIME_NONE) {
        info->runtime = from_token;
        info->runtime_status = NX_STATUS_DETECTED;
        if (from_path != NX_RUNTIME_NONE && from_path == from_token) {
            info->runtime_confidence = NX_CONFIDENCE_HIGH;
        } else {
            info->runtime_confidence = (token != NULL) ? NX_CONFIDENCE_MEDIUM : NX_CONFIDENCE_LOW;
        }
    } else if (from_path == NX_RUNTIME_UNKNOWN) {
        info->runtime = NX_RUNTIME_UNKNOWN;
        info->runtime_status = NX_STATUS_UNKNOWN;
        info->runtime_confidence = NX_CONFIDENCE_NONE;
        (void)nx_evidence_add(&info->evidence, "runtime/conclusion", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE,
                              "cgroup path has only a Kubernetes-like hint");
    } else if (from_path != NX_RUNTIME_NONE) {
        info->runtime = from_path;
        info->runtime_status = NX_STATUS_DETECTED;
        info->runtime_confidence = NX_CONFIDENCE_LOW;
    } else {
        bool container_present = signals->marker_dockerenv || signals->marker_containerenv ||
                                 signals->pid1_container_env[0] != '\0' ||
                                 signals->overlay_over_container_storage;
        info->runtime = container_present ? NX_RUNTIME_UNKNOWN : NX_RUNTIME_NONE;
        info->runtime_status = container_present ? NX_STATUS_UNKNOWN : NX_STATUS_NOT_DETECTED;
        info->runtime_confidence = NX_CONFIDENCE_NONE;
        (void)nx_evidence_add(&info->evidence, "runtime/conclusion",
                              info->runtime_status, NX_CONFIDENCE_NONE,
                              container_present ? "container present, runtime not identified"
                                                : "no container runtime observed");
    }
    nx_detect_orchestration(root, info);
    return NX_OK;
}
