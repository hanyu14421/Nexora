#include "nexora/environment/init.h"

#include <stdio.h>
#include <string.h>

#include "nexora/common/io.h"

static const char *const NX_INIT_HOST_NAMES[] = {
    "systemd", "init", "openrc-init", "runit", "s6-svscan", "procd", "busybox-init",
};

static const char *const NX_INIT_AGENT_NAMES[] = {
    "tini", "dumb-init", "catatonit", "pause", "containerd-shim", "conmon",
};

static bool nx_init_name_matches(const char *name, const char *const *list, size_t count)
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

void nx_init_info_init(nx_init_info *info)
{
    if (info == NULL) {
        return;
    }
    memset(info, 0, sizeof(*info));
    info->status = NX_STATUS_UNKNOWN;
    info->confidence = NX_CONFIDENCE_NONE;
    nx_evidence_init(&info->evidence);
}

nx_error nx_init_detect(const char *root, const nx_container_info *container, nx_init_info *info)
{
    nx_error err;
    bool container_confirmed;

    if (info == NULL || container == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_init_info_init(info);
    container_confirmed = container->status == NX_STATUS_DETECTED;

    err = nx_io_read_first_line(root, "/proc/1/comm", info->name, sizeof(info->name));
    if (err != NX_OK) {
        info->status = nx_status_from_error(err);
        (void)nx_evidence_add(&info->evidence, "proc/1/comm", info->status, NX_CONFIDENCE_NONE,
                              "%s, init identity unknown", nx_error_name(err));
        return NX_OK;
    }
    info->status = NX_STATUS_DETECTED;
    (void)nx_evidence_add(&info->evidence, "proc/1/comm", NX_STATUS_DETECTED,
                          NX_CONFIDENCE_MEDIUM, "comm=%s", info->name);

    if (nx_io_read_link(root, "/proc/1/exe", info->exe, sizeof(info->exe)) == NX_OK) {
        (void)nx_evidence_add(&info->evidence, "proc/1/exe", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_LOW, "exe=%s", info->exe);
    } else {
        (void)nx_evidence_add(&info->evidence, "proc/1/exe", NX_STATUS_INACCESSIBLE,
                              NX_CONFIDENCE_NONE, "exe link not readable");
    }

    info->is_container_agent =
        nx_init_name_matches(info->name, NX_INIT_AGENT_NAMES,
                             sizeof(NX_INIT_AGENT_NAMES) / sizeof(NX_INIT_AGENT_NAMES[0]));

    if (container_confirmed) {
        info->is_host_init = false;
        info->confidence = NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&info->evidence, "init/conclusion", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM,
                              "pid1 is the init of the container PID namespace; host init is not observable");
        return NX_OK;
    }

    if (info->is_container_agent) {
        info->is_host_init = false;
        info->confidence = NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&info->evidence, "init/conclusion", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM,
                              "pid1 %s is a container supervisor", info->name);
        return NX_OK;
    }

    if (container->status == NX_STATUS_NOT_DETECTED &&
        nx_init_name_matches(info->name, NX_INIT_HOST_NAMES,
                             sizeof(NX_INIT_HOST_NAMES) / sizeof(NX_INIT_HOST_NAMES[0])) &&
        !container->suspected) {
        info->is_host_init = true;
        info->confidence = NX_CONFIDENCE_HIGH;
        (void)nx_evidence_add(&info->evidence, "init/conclusion", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "pid1 %s is a system init on a host", info->name);
        return NX_OK;
    }

    info->is_host_init = false;
    info->confidence = NX_CONFIDENCE_NONE;
    (void)nx_evidence_add(&info->evidence, "init/conclusion", NX_STATUS_UNKNOWN,
                          NX_CONFIDENCE_NONE,
                          "pid1 comm=%s cannot be attributed to host or container", info->name);
    return NX_OK;
}
