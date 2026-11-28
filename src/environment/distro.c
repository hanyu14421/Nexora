#include "nexora/environment/distro.h"

#include <stdio.h>
#include <string.h>

#include "nexora/common/io.h"

void nx_distro_info_init(nx_distro_info *info)
{
    if (info == NULL) {
        return;
    }
    memset(info, 0, sizeof(*info));
    info->status = NX_STATUS_UNKNOWN;
    info->confidence = NX_CONFIDENCE_NONE;
    nx_evidence_init(&info->evidence);
}

static void nx_copy_field(char *dst, size_t cap, const char *text, const char *key)
{
    char value[NX_VALUE_MAX];

    if (nx_io_lookup_keyvalue(text, key, value, sizeof(value)) == NX_OK) {
        (void)snprintf(dst, cap, "%.*s", (int)(cap - 1u), value);
    } else {
        dst[0] = '\0';
    }
}

nx_error nx_distro_parse(const char *text, const char *source, nx_distro_info *info)
{
    const char *label = (source != NULL) ? source : "os-release";

    if (text == NULL || info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_distro_info_init(info);
    (void)snprintf(info->source, sizeof(info->source), "%s", label);

    nx_copy_field(info->id, sizeof(info->id), text, "ID");
    nx_copy_field(info->name, sizeof(info->name), text, "NAME");
    nx_copy_field(info->version_id, sizeof(info->version_id), text, "VERSION_ID");
    nx_copy_field(info->version_codename, sizeof(info->version_codename), text,
                  "VERSION_CODENAME");
    nx_copy_field(info->pretty_name, sizeof(info->pretty_name), text, "PRETTY_NAME");

    if (info->id[0] == '\0') {
        info->status = NX_STATUS_UNKNOWN;
        info->confidence = NX_CONFIDENCE_NONE;
        (void)nx_evidence_add(&info->evidence, label, NX_STATUS_UNKNOWN, NX_CONFIDENCE_NONE,
                              "os-release present but ID is missing");
        return NX_ERR_PARSE;
    }
    info->status = NX_STATUS_DETECTED;
    info->confidence = info->version_id[0] != '\0' ? NX_CONFIDENCE_HIGH : NX_CONFIDENCE_MEDIUM;
    (void)nx_evidence_add(&info->evidence, label, NX_STATUS_DETECTED, info->confidence,
                          "id=%s name=%s version=%s codename=%s", info->id, info->name,
                          info->version_id, info->version_codename);
    return NX_OK;
}

nx_error nx_distro_detect(const char *root, nx_distro_info *info)
{
    static const char *const candidates[] = {"/etc/os-release", "/usr/lib/os-release"};
    char text[2048];
    nx_status last_status = NX_STATUS_UNKNOWN;

    if (info == NULL) {
        return NX_ERR_INVALID_ARGUMENT;
    }
    nx_distro_info_init(info);

    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        nx_error err = nx_io_read_file(root, candidates[i], text, sizeof(text), NULL);
        if (err == NX_OK) {
            nx_error parse_err = nx_distro_parse(text, candidates[i], info);
            if (parse_err == NX_OK) {
                return NX_OK;
            }
            last_status = info->status;
            continue;
        }
        last_status = nx_status_from_error(err);
        (void)nx_evidence_add(&info->evidence, candidates[i], last_status, NX_CONFIDENCE_NONE,
                              "%s", nx_error_name(err));
    }
    info->status = last_status;
    if (info->status == NX_STATUS_NOT_DETECTED) {
        info->status = NX_STATUS_UNKNOWN;
    }
    (void)nx_evidence_add(&info->evidence, "distro/summary", info->status, NX_CONFIDENCE_NONE,
                          "no readable os-release file");
    return NX_OK;
}
