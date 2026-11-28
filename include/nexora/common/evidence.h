/* Evidence records: every conclusion in Nexora must be explainable by the
 * inputs it was derived from. A conclusion without evidence is a bug. */
#ifndef NEXORA_COMMON_EVIDENCE_H
#define NEXORA_COMMON_EVIDENCE_H

#include <stdbool.h>
#include <stddef.h>

#include "nexora/common/status.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NX_EVIDENCE_MAX 40
#define NX_EVIDENCE_DETAIL_MAX 192

typedef struct {
    /* Static literal identifying the probe, e.g. "proc/1/environ". */
    const char *source;
    /* Human readable observation, e.g. "container=docker". */
    char detail[NX_EVIDENCE_DETAIL_MAX];
    nx_status status;
    nx_confidence confidence;
} nx_evidence;

typedef struct {
    nx_evidence items[NX_EVIDENCE_MAX];
    size_t count;
    /* Number of observations dropped because the list was full. A non-zero
     * value degrades the confidence of the enclosing conclusion. */
    size_t dropped;
} nx_evidence_list;

void nx_evidence_init(nx_evidence_list *list);

/* Append one observation. Returns false when the list was full; the record
 * still counts against `dropped` so callers can lower confidence. */
bool nx_evidence_add(nx_evidence_list *list, const char *source, nx_status status,
                     nx_confidence confidence, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 5, 6)))
#endif
    ;

const nx_evidence *nx_evidence_find(const nx_evidence_list *list, const char *source);

size_t nx_evidence_count_status(const nx_evidence_list *list, nx_status status);

nx_confidence nx_evidence_max_confidence(const nx_evidence_list *list, nx_status status);

#ifdef __cplusplus
}
#endif
#endif /* NEXORA_COMMON_EVIDENCE_H */
