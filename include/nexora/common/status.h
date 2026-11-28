/* Nexora - result status and confidence model.
 *
 * Every probe in Nexora reports a status instead of a boolean, because
 * "we could not look" must never be reported as "it is not there".
 */
#ifndef NEXORA_COMMON_STATUS_H
#define NEXORA_COMMON_STATUS_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    /* Evidence in the observable scope confirms the thing. */
    NX_STATUS_DETECTED = 0,
    /* The probe ran and found nothing. Absence is only claimed inside the
     * observable scope, never as an absolute statement. */
    NX_STATUS_NOT_DETECTED = 1,
    /* Probe could not gather enough (or gathered conflicting) evidence. */
    NX_STATUS_UNKNOWN = 2,
    /* Probe was blocked: missing permission, hidden path, restricted proc. */
    NX_STATUS_INACCESSIBLE = 3,
    /* Probe itself failed (I/O error, parse failure, internal bug). */
    NX_STATUS_ERROR = 4
} nx_status;

typedef enum {
    NX_CONFIDENCE_NONE = 0,
    NX_CONFIDENCE_LOW = 1,
    NX_CONFIDENCE_MEDIUM = 2,
    NX_CONFIDENCE_HIGH = 3
} nx_confidence;

const char *nx_status_name(nx_status status);
const char *nx_confidence_name(nx_confidence confidence);

/* True when the status is a real observation (positive or negative) rather
 * than an inability to observe. */
bool nx_status_is_conclusive(nx_status status);

/* Numeric weight used when combining evidence; inconclusive statuses are 0. */
unsigned nx_status_weight(nx_status status);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_COMMON_STATUS_H */
