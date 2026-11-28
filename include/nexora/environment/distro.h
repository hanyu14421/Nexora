/* Distribution identification. Parsed from os-release, never inferred from
 * kernel flavour or package manager presence. */
#ifndef NEXORA_ENVIRONMENT_DISTRO_H
#define NEXORA_ENVIRONMENT_DISTRO_H

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_DISTRO_ID_MAX 64
#define NX_DISTRO_NAME_MAX 128
#define NX_DISTRO_PRETTY_MAX 192
#define NX_DISTRO_VER_MAX 64

typedef struct {
    nx_status status;
    char id[NX_DISTRO_ID_MAX];
    char name[NX_DISTRO_NAME_MAX];
    char version_id[NX_DISTRO_VER_MAX];
    char version_codename[NX_DISTRO_VER_MAX];
    char pretty_name[NX_DISTRO_PRETTY_MAX];
    char source[64];
    nx_confidence confidence;
    nx_evidence_list evidence;
} nx_distro_info;

void nx_distro_info_init(nx_distro_info *info);
nx_error nx_distro_parse(const char *text, const char *source, nx_distro_info *info);
nx_error nx_distro_detect(const char *root, nx_distro_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_DISTRO_H */
