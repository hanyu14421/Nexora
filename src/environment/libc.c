#define _GNU_SOURCE

#include "nexora/environment/libc.h"

#include <stdio.h>
#include <string.h>

#include "nexora/common/io.h"

#if defined(__GLIBC__)
#include <gnu/libc-version.h>
#endif

const char *nx_libc_type_name(nx_libc_type type)
{
    switch (type) {
    case NX_LIBC_GLIBC:
        return "glibc";
    case NX_LIBC_MUSL:
        return "musl";
    case NX_LIBC_OTHER:
        return "other";
    case NX_LIBC_UNKNOWN:
    default:
        return "unknown";
    }
}

nx_error nx_libc_detect(const char *root, nx_libc_info *info)
{
    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    memset(info, 0, sizeof(*info));
    nx_evidence_init(&info->evidence);
    (void)root;
    info->type = NX_LIBC_UNKNOWN;
    info->status = NX_STATUS_UNKNOWN;

#if defined(__GLIBC__)
    info->type = NX_LIBC_GLIBC;
    info->status = NX_STATUS_DETECTED;
    info->confidence = NX_CONFIDENCE_HIGH;
#if defined(__GLIBC__) && defined(__GLIBC_MINOR__)
    (void)snprintf(info->version, sizeof(info->version), "%d.%d", __GLIBC__, __GLIBC_MINOR__);
#endif
#if defined(__GLIBC__)
    if (info->version[0] == '\0') {
        (void)snprintf(info->version, sizeof(info->version), "%s", gnu_get_libc_version());
    }
#endif
    (void)nx_evidence_add(&info->evidence, "compile-time/glibc", NX_STATUS_DETECTED,
                          NX_CONFIDENCE_HIGH, "__GLIBC__=%d version=%s", __GLIBC__,
                          info->version);
    return NX_OK;
#else
    bool musl_loader = nx_io_dir_has_prefix(root, "/lib", "ld-musl-") ||
                       nx_io_dir_has_prefix(root, "/usr/lib", "ld-musl-");
    if (musl_loader) {
        info->type = NX_LIBC_MUSL;
        info->status = NX_STATUS_DETECTED;
        info->confidence = NX_CONFIDENCE_MEDIUM;
        (void)nx_evidence_add(&info->evidence, "loader/ld-musl", NX_STATUS_DETECTED,
                              NX_CONFIDENCE_MEDIUM,
                              "musl dynamic loader present; version not exposed at compile time");
        return NX_OK;
    }
    (void)nx_evidence_add(&info->evidence, "loader/ld-musl", NX_STATUS_NOT_DETECTED,
                          NX_CONFIDENCE_LOW,
                          "not built against glibc and no musl loader found");
    info->type = NX_LIBC_OTHER;
    info->status = NX_STATUS_UNKNOWN;
    info->confidence = NX_CONFIDENCE_NONE;
    return NX_OK;
#endif
}
