#include "nexora/environment/container.h"

#include <stdio.h>
#include <string.h>

#include "nexora/common/io.h"
#include "nexora/environment/cgroup.h"
#include "nexora/environment/mountinfo.h"
#include "nexora/environment/namespace.h"

#define NX_ENV_FILE_MAX 4096
#define NX_MOUNTINFO_MAX 16384

static const char *const NX_HOST_INIT_NAMES[] = {
    "systemd", "init", "openrc-init", "runit", "s6-svscan", "busybox-init", "procd",
};

static const char *const NX_CONTAINER_AGENT_NAMES[] = {
    "tini", "dumb-init", "catatonit", "pause", "containerd-shim", "containerd-shim-runc-v2",
    "slirp4netns", "conmon", "systemd-nspawn",
};

static bool nx_name_in_list(const char *name, const char *const *list, size_t count)
{
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        if (strcmp(name, list[i]) == 0) {
            return true;
        }
    }
    return false;
}

void nx_container_signals_init(nx_container_signals *signals)
{
    if (signals == NULL) {
        return;
    }
    memset(signals, 0, sizeof(*signals));
    signals->pid1_environ_status = NX_STATUS_UNKNOWN;
    signals->proc1_status = NX_STATUS_UNKNOWN;
    signals->pid_ns_status = NX_STATUS_UNKNOWN;
}

static void nx_probe_account(nx_container_signals *signals, nx_status status)
{
    signals->total_probes++;
    if (status != NX_STATUS_DETECTED && status != NX_STATUS_NOT_DETECTED) {
        signals->unreadable_probes++;
    }
}

static void nx_collect_markers(const char *root, nx_container_signals *signals,
                               nx_evidence_list *evidence)
{
    nx_status md = nx_io_probe_exists(root, "/.dockerenv");
    nx_status mc = nx_io_probe_exists(root, "/run/.containerenv");

    signals->marker_dockerenv = (md == NX_STATUS_DETECTED);
    signals->marker_containerenv = (mc == NX_STATUS_DETECTED);
    nx_probe_account(signals, md);
    nx_probe_account(signals, mc);

    if (signals->marker_dockerenv) {
        (void)nx_evidence_add(evidence, "/.dockerenv", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_LOW, "docker marker file present (type hint only)");
    } else {
        (void)nx_evidence_add(evidence, "/.dockerenv", md, NX_CONFIDENCE_LOW,
                              "marker check: %s", nx_status_name(md));
    }
    if (signals->marker_containerenv) {
        (void)nx_evidence_add(evidence, "/run/.containerenv", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_LOW, "podman marker file present (type hint only)");
    } else {
        (void)nx_evidence_add(evidence, "/run/.containerenv", mc, NX_CONFIDENCE_LOW,
                              "marker check: %s", nx_status_name(mc));
    }
    char container_file[64];
    nx_error file_err = nx_io_read_first_line(root, "/run/systemd/container", container_file,
                                             sizeof(container_file));
    if (file_err == NX_OK && container_file[0] != '\0') {
        signals->systemd_container_file = true;
        (void)snprintf(signals->systemd_container_value,
                       sizeof(signals->systemd_container_value), "%.31s", container_file);
        (void)nx_evidence_add(evidence, "/run/systemd/container", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "value=%s", container_file);
        nx_probe_account(signals, NX_STATUS_DETECTED);
    } else {
        nx_status fallback = nx_status_from_error(file_err);
        if (file_err == NX_OK) {
            fallback = NX_STATUS_NOT_DETECTED;
        }
        (void)nx_evidence_add(evidence, "/run/systemd/container", fallback, NX_CONFIDENCE_LOW,
                              "file absent, empty or unreadable");
        nx_probe_account(signals, fallback);
    }
}

static void nx_collect_pid1_environ(const char *root, nx_container_signals *signals,
                                    nx_evidence_list *evidence)
{
    char value[NX_TOKEN_MAX];
    nx_error err;
    bool comm_readable = false;
    bool any_unreadable = false;

    err = nx_io_lookup_environ(root, "/proc/1/environ", "container", value, sizeof(value));
    signals->pid1_environ_status = nx_status_from_error(err);
    nx_probe_account(signals, signals->pid1_environ_status);
    if (err == NX_OK) {
        (void)snprintf(signals->pid1_container_env, sizeof(signals->pid1_container_env), "%s",
                       value);
        (void)nx_evidence_add(evidence, "proc/1/environ", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "container=%s", value);
    } else if (err == NX_ERR_NOT_FOUND) {
        (void)nx_evidence_add(evidence, "proc/1/environ", NX_STATUS_NOT_DETECTED,
                              NX_CONFIDENCE_MEDIUM,
                              "readable but no container= marker (absence is not proof)");
    } else {
        (void)nx_evidence_add(evidence, "proc/1/environ", signals->pid1_environ_status,
                              NX_CONFIDENCE_NONE, "%s", nx_error_name(err));
        any_unreadable = true;
    }

    char comm[64];
    nx_error comm_err = nx_io_read_first_line(root, "/proc/1/comm", comm, sizeof(comm));
    if (comm_err == NX_OK) {
        comm_readable = true;
        nx_probe_account(signals, NX_STATUS_DETECTED);
        signals->known_host_init =
            nx_name_in_list(comm, NX_HOST_INIT_NAMES,
                            sizeof(NX_HOST_INIT_NAMES) / sizeof(NX_HOST_INIT_NAMES[0]));
        signals->container_init_process =
            nx_name_in_list(comm, NX_CONTAINER_AGENT_NAMES,
                            sizeof(NX_CONTAINER_AGENT_NAMES) / sizeof(NX_CONTAINER_AGENT_NAMES[0]));
        if (signals->known_host_init) {
            (void)nx_evidence_add(evidence, "proc/1/comm", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_MEDIUM, "pid1 comm=%s (system init)", comm);
        } else if (signals->container_init_process) {
            (void)nx_evidence_add(evidence, "proc/1/comm", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_MEDIUM, "pid1 comm=%s (container supervisor)",
                                  comm);
        } else {
            (void)nx_evidence_add(evidence, "proc/1/comm", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_LOW, "pid1 comm=%s (not classified)", comm);
        }
    } else {
        signals->proc1_status = NX_STATUS_INACCESSIBLE;
        any_unreadable = true;
        nx_probe_account(signals, nx_status_from_error(comm_err));
        (void)nx_evidence_add(evidence, "proc/1/comm", NX_STATUS_INACCESSIBLE,
                              NX_CONFIDENCE_NONE, "cannot read pid1 comm");
    }
    if (signals->pid1_environ_status == NX_STATUS_INACCESSIBLE ||
        signals->pid1_environ_status == NX_STATUS_ERROR) {
        signals->proc1_status = NX_STATUS_INACCESSIBLE;
    } else if (!any_unreadable && comm_readable) {
        signals->proc1_status = NX_STATUS_DETECTED;
    } else if (!any_unreadable) {
        signals->proc1_status = NX_STATUS_UNKNOWN;
    }
}

static void nx_collect_mounts(const char *root, nx_container_signals *signals,
                              nx_evidence_list *evidence)
{
    static char text[NX_MOUNTINFO_MAX];
    nx_mountinfo_info info;

    nx_mountinfo_info_init(&info);
    if (nx_io_read_file(root, "/proc/self/mountinfo", text, sizeof(text), NULL) == NX_OK) {
        nx_probe_account(signals, NX_STATUS_DETECTED);
        (void)nx_mountinfo_parse(text, &info);
        signals->overlay_root = info.root_overlay;
        signals->virtiofs_root = info.root_virtiofs;
        signals->container_storage_paths = info.container_storage_paths;
        signals->overlay_over_container_storage = info.overlay_over_container_storage;
        if (info.root_mounted) {
            (void)nx_evidence_add(evidence, "mountinfo/root", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_MEDIUM, "fstype=%s source=%s",
                                  info.root_fstype, info.root_source);
        }
        if (info.root_overlay) {
            (void)nx_evidence_add(evidence, "mountinfo/overlay-root", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_MEDIUM,
                                  "overlay root filesystem is a container style root");
        }
        if (info.root_virtiofs) {
            (void)nx_evidence_add(evidence, "mountinfo/virtiofs-root", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_LOW,
                                  "virtualized root filesystem (sandbox / VM root)");
        }
        if (info.overlay_over_container_storage) {
            (void)nx_evidence_add(evidence, "mountinfo/overlay-lowerdir", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_MEDIUM,
                                  "overlay lowerdir references container/sandbox storage");
        }
        if (info.container_storage_paths) {
            (void)nx_evidence_add(evidence, "mountinfo/storage-paths", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_LOW,
                                  "container runtime storage paths are visible in mounts");
        }
    } else {
        (void)nx_evidence_add(evidence, "proc/self/mountinfo", NX_STATUS_INACCESSIBLE,
                              NX_CONFIDENCE_NONE, "cannot read mount table");
        nx_probe_account(signals, NX_STATUS_INACCESSIBLE);
    }
    nx_probe_account(signals, info.root_mounted ? NX_STATUS_DETECTED : NX_STATUS_UNKNOWN);
}

static void nx_collect_cgroup(const char *root, nx_container_signals *signals,
                              nx_evidence_list *evidence)
{
    nx_cgroup_info cg;
    nx_error err;

    nx_cgroup_info_init(&cg);
    err = nx_cgroup_detect(root, &cg);
    if (err == NX_OK && cg.status != NX_STATUS_ERROR &&
        cg.status != NX_STATUS_UNKNOWN) {
        signals->cgroup_scope_depth = cg.container_scope_depth;
        signals->cgroup_container_scope = signals->cgroup_scope_depth > 0;
        (void)nx_evidence_add(evidence, "proc/self/cgroup", cg.status,
                              NX_CONFIDENCE_MEDIUM, "path=%s unified=%s depth=%d",
                              cg.self_path[0] != '\0' ? cg.self_path : "-",
                              cg.self_v2_path[0] != '\0' ? cg.self_v2_path : "-",
                              signals->cgroup_scope_depth);
        nx_probe_account(signals, cg.status);
    } else {
        nx_status status = nx_status_from_error(err);
        if (err == NX_OK) {
            status = NX_STATUS_ERROR;
        }
        (void)nx_evidence_add(evidence, "proc/self/cgroup", status,
                              NX_CONFIDENCE_NONE,
                              "cgroup membership unavailable or incomplete");
        nx_probe_account(signals, status);
    }
}

static void nx_collect_nspid(const char *root, nx_container_signals *signals,
                             nx_evidence_list *evidence)
{
    char text[8192];

    if (nx_io_read_file(root, "/proc/self/status", text, sizeof(text), NULL) == NX_OK) {
        nx_probe_account(signals, NX_STATUS_DETECTED);
        signals->self_nspid_depth = (int)nx_io_nspid_depth(text);
        if (signals->self_nspid_depth >= 1) {
            (void)nx_evidence_add(evidence, "proc/self/status", NX_STATUS_DETECTED,
                                  NX_CONFIDENCE_MEDIUM, "nspid_depth=%d",
                                  signals->self_nspid_depth);
        }
    } else {
        (void)nx_evidence_add(evidence, "proc/self/status", NX_STATUS_INACCESSIBLE,
                              NX_CONFIDENCE_NONE, "cannot read own status");
        nx_probe_account(signals, NX_STATUS_INACCESSIBLE);
    }

    if (nx_io_read_file(root, "/proc/1/status", text, sizeof(text), NULL) == NX_OK) {
        nx_probe_account(signals, NX_STATUS_DETECTED);
        size_t depth = nx_io_nspid_depth(text);
        signals->pid1_nspid_depth = (int)depth;
        (void)nx_evidence_add(evidence, "proc/1/status", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM, "nspid_depth=%d", (int)depth);
    } else {
        (void)nx_evidence_add(evidence, "proc/1/status", NX_STATUS_INACCESSIBLE,
                              NX_CONFIDENCE_NONE, "cannot read pid1 status");
        nx_probe_account(signals, NX_STATUS_INACCESSIBLE);
        if (signals->proc1_status != NX_STATUS_INACCESSIBLE) {
            signals->proc1_status = NX_STATUS_INACCESSIBLE;
        }
    }
}

static void nx_collect_pid_namespace(const char *root, nx_container_signals *signals,
                                     nx_evidence_list *evidence)
{
    nx_status status = nx_namespace_pid_init(root, &signals->pid_ns_is_init);

    signals->pid_ns_status = status;
    nx_probe_account(signals, status);
    if (status == NX_STATUS_DETECTED) {
        (void)nx_evidence_add(evidence, "proc/self/ns/pid", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "initial_pid_namespace=%s",
                              signals->pid_ns_is_init ? "yes" : "no");
    } else {
        (void)nx_evidence_add(evidence, "proc/self/ns/pid", status, NX_CONFIDENCE_NONE,
                              "cannot compare pid namespace inode");
    }
}

nx_error nx_container_signals_collect(const char *root, nx_container_signals *signals,
                                      nx_evidence_list *evidence)
{
    if (signals == NULL || evidence == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_container_signals_init(signals);
    nx_collect_markers(root, signals, evidence);
    nx_collect_pid1_environ(root, signals, evidence);
    nx_collect_mounts(root, signals, evidence);
    nx_collect_cgroup(root, signals, evidence);
    nx_collect_nspid(root, signals, evidence);
    nx_collect_pid_namespace(root, signals, evidence);
    return NX_OK;
}
