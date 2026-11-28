#include "nexora/environment/capabilities.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nexora/common/io.h"

static const char *const NX_CAP_NAMES[] = {
    "CAP_CHOWN",           "CAP_DAC_OVERRIDE",   "CAP_DAC_READ_SEARCH", "CAP_FOWNER",
    "CAP_FSETID",          "CAP_KILL",           "CAP_SETGID",          "CAP_SETUID",
    "CAP_SETPCAP",         "CAP_LINUX_IMMUTABLE", "CAP_NET_BIND_SERVICE", "CAP_NET_BROADCAST",
    "CAP_NET_ADMIN",       "CAP_NET_RAW",        "CAP_IPC_LOCK",        "CAP_IPC_OWNER",
    "CAP_SYS_MODULE",      "CAP_SYS_RAWIO",      "CAP_SYS_CHROOT",      "CAP_SYS_PTRACE",
    "CAP_SYS_PACCT",       "CAP_SYS_ADMIN",      "CAP_SYS_BOOT",        "CAP_SYS_NICE",
    "CAP_SYS_RESOURCE",    "CAP_SYS_TIME",       "CAP_SYS_TTY_CONFIG",  "CAP_MKNOD",
    "CAP_LEASE",           "CAP_AUDIT_WRITE",    "CAP_AUDIT_CONTROL",   "CAP_SETFCAP",
    "CAP_MAC_OVERRIDE",    "CAP_MAC_ADMIN",      "CAP_SYSLOG",          "CAP_WAKE_ALARM",
    "CAP_BLOCK_SUSPEND",   "CAP_AUDIT_READ",     "CAP_PERFMON",         "CAP_BPF",
    "CAP_CHECKPOINT_RESTORE",
};

const char *nx_capability_name(unsigned bit)
{
    if (bit < sizeof(NX_CAP_NAMES) / sizeof(NX_CAP_NAMES[0])) {
        return NX_CAP_NAMES[bit];
    }
    return "CAP_UNKNOWN";
}

void nx_capability_info_init(nx_capability_info *info)
{
    if (info == NULL) {
        return;
    }
    memset(info, 0, sizeof(*info));
    info->status = NX_STATUS_UNKNOWN;
    info->confidence = NX_CONFIDENCE_NONE;
    nx_evidence_init(&info->evidence);
}

static bool nx_parse_identity(const char *text, const char *field, unsigned *real,
                              unsigned *effective)
{
    char value[NX_VALUE_MAX];
    unsigned r = 0;
    unsigned e = 0;

    if (nx_io_lookup_status_field(text, field, value, sizeof(value)) != NX_OK) {
        return false;
    }
    if (sscanf(value, "%u %u", &r, &e) < 2) {
        return false;
    }
    *real = r;
    *effective = e;
    return true;
}

static void nx_decode_effective(nx_capability_info *info)
{
    char hex[NX_CAP_HEX_MAX];
    unsigned long long mask;
    char *end = NULL;

    (void)snprintf(hex, sizeof(hex), "%s", info->effective);
    if (hex[0] == '\0') {
        return;
    }
    mask = strtoull(hex, &end, 16);
    if (end == hex) {
        return;
    }
    info->effective_empty = (mask == 0ULL);
    for (unsigned bit = 0; bit < 64u; bit++) {
        if ((mask & (1ULL << bit)) == 0ULL) {
            continue;
        }
        info->names_total++;
        if (info->name_count < NX_CAP_LIST_MAX) {
            (void)snprintf(info->names[info->name_count], NX_CAP_NAME_MAX, "%s",
                           nx_capability_name(bit));
            info->name_count++;
        }
    }
}

nx_error nx_capability_parse_status(const char *text, nx_capability_info *info)
{
    if (text == NULL || info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_capability_info_init(info);

    info->identity_known = nx_parse_identity(text, "Uid", &info->uid, &info->euid);
    if (!info->identity_known) {
        (void)nx_evidence_add(&info->evidence, "proc/self/status/Uid", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE, "uid fields missing");
    }
    if (!nx_parse_identity(text, "Gid", &info->gid, &info->egid)) {
        (void)nx_evidence_add(&info->evidence, "proc/self/status/Gid", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE, "gid fields missing");
    }
    if (info->identity_known) {
        (void)nx_evidence_add(&info->evidence, "proc/self/status/Uid", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "uid=%u euid=%u", info->uid, info->euid);
        (void)nx_evidence_add(&info->evidence, "proc/self/status/Gid", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "gid=%u egid=%u", info->gid, info->egid);
    }

    if (nx_io_lookup_status_field(text, "CapEff", info->effective,
                                  sizeof(info->effective)) == NX_OK) {
        (void)nx_evidence_add(&info->evidence, "proc/self/status/CapEff", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_HIGH, "mask=%s", info->effective);
        nx_decode_effective(info);
    } else {
        (void)nx_evidence_add(&info->evidence, "proc/self/status/CapEff", NX_STATUS_UNKNOWN,
                              NX_CONFIDENCE_NONE, "CapEff unavailable");
    }
    if (nx_io_lookup_status_field(text, "CapPrm", info->permitted,
                                  sizeof(info->permitted)) == NX_OK) {
        info->permitted_empty = strtoull(info->permitted, NULL, 16) == 0ULL;
    }
    if (nx_io_lookup_status_field(text, "CapBnd", info->bounding,
                                  sizeof(info->bounding)) == NX_OK) {
        info->bounding_empty = strtoull(info->bounding, NULL, 16) == 0ULL;
    }

    info->status = NX_STATUS_DETECTED;
    info->confidence = (info->identity_known && info->effective[0] != '\0')
                           ? NX_CONFIDENCE_HIGH
                           : NX_CONFIDENCE_LOW;
    (void)nx_evidence_add(&info->evidence, "capabilities/conclusion", NX_STATUS_DETECTED,
                          info->confidence, "effective=%s permitted=%s bounding=%s",
                          info->effective, info->permitted, info->bounding);
    return NX_OK;
}

nx_error nx_capability_detect(const char *root, nx_capability_info *info)
{
    char text[8192];
    nx_error err;

    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_capability_info_init(info);
    err = nx_io_read_file(root, "/proc/self/status", text, sizeof(text), NULL);
    if (err != NX_OK) {
        info->status = nx_status_from_error(err);
        (void)nx_evidence_add(&info->evidence, "proc/self/status", info->status,
                              NX_CONFIDENCE_NONE, "%s", nx_error_name(err));
        return NX_OK;
    }
    return nx_capability_parse_status(text, info);
}
