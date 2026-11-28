#include "nexora/environment/kernel.h"

#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>

void nx_kernel_info_init(nx_kernel_info *info)
{
    if (info == NULL) {
        return;
    }
    memset(info, 0, sizeof(*info));
    info->status = NX_STATUS_UNKNOWN;
    nx_evidence_init(&info->evidence);
}

nx_error nx_kernel_detect(nx_kernel_info *info)
{
    struct utsname uts;

    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_kernel_info_init(info);
    if (uname(&uts) != 0) {
        info->status = NX_STATUS_ERROR;
        (void)nx_evidence_add(&info->evidence, "uname", NX_STATUS_ERROR, NX_CONFIDENCE_NONE,
                              "uname failed");
        return NX_ERR_IO;
    }
    (void)snprintf(info->release, sizeof(info->release), "%s", uts.release);
    (void)snprintf(info->version, sizeof(info->version), "%s", uts.version);
    (void)snprintf(info->machine, sizeof(info->machine), "%s", uts.machine);
    info->status = NX_STATUS_DETECTED;

    unsigned major = 0;
    unsigned minor = 0;
    unsigned patch = 0;
    char tail = '\0';
    if (sscanf(uts.release, "%u.%u.%u%c", &major, &minor, &patch, &tail) >= 2) {
        info->major = major;
        info->minor = minor;
        info->patch = patch;
        info->parsed_version = true;
    } else {
        info->parsed_version = false;
    }
    (void)nx_evidence_add(&info->evidence, "uname/release", NX_STATUS_DETECTED,
                          NX_CONFIDENCE_HIGH, "release=%s parsed=%s", uts.release,
                          info->parsed_version ? "yes" : "no");
    return NX_OK;
}
