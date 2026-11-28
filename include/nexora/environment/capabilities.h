/* Identity and Linux capability observation from /proc/self/status.
 *
 * Capabilities are reported as facts. Nexora never derives permissions or
 * security boundaries from them. */
#ifndef NEXORA_ENVIRONMENT_CAPABILITIES_H
#define NEXORA_ENVIRONMENT_CAPABILITIES_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/error.h"
#include "nexora/common/evidence.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_CAP_HEX_MAX 20
#define NX_CAP_NAME_MAX 32
#define NX_CAP_LIST_MAX 16

typedef struct {
    nx_status status;
    unsigned uid;
    unsigned euid;
    unsigned gid;
    unsigned egid;
    bool identity_known;
    char effective[NX_CAP_HEX_MAX];
    char permitted[NX_CAP_HEX_MAX];
    char bounding[NX_CAP_HEX_MAX];
    bool effective_empty;
    bool permitted_empty;
    bool bounding_empty;
    char names[NX_CAP_LIST_MAX][NX_CAP_NAME_MAX];
    size_t name_count;
    size_t names_total;
    nx_confidence confidence;
    nx_evidence_list evidence;
} nx_capability_info;

const char *nx_capability_name(unsigned bit);

void nx_capability_info_init(nx_capability_info *info);

/* Parse the identity and capability fields out of a status file text. */
nx_error nx_capability_parse_status(const char *text, nx_capability_info *info);

nx_error nx_capability_detect(const char *root, nx_capability_info *info);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_ENVIRONMENT_CAPABILITIES_H */
