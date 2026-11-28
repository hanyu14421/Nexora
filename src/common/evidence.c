#include "nexora/common/evidence.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void nx_evidence_init(nx_evidence_list *list)
{
    if (list == NULL) {
        return;
    }
    list->count = 0;
    list->dropped = 0;
}

bool nx_evidence_add(nx_evidence_list *list, const char *source, nx_status status,
                     nx_confidence confidence, const char *fmt, ...)
{
    nx_evidence *slot;
    va_list args;

    if (list == NULL || source == NULL) {
        return false;
    }
    if (list->count >= NX_EVIDENCE_MAX) {
        list->dropped++;
        return false;
    }
    slot = &list->items[list->count];
    slot->source = source;
    slot->status = status;
    slot->confidence = confidence;
    slot->detail[0] = '\0';
    if (fmt != NULL) {
        va_start(args, fmt);
        (void)vsnprintf(slot->detail, sizeof(slot->detail), fmt, args);
        va_end(args);
    }
    list->count++;
    return true;
}

const nx_evidence *nx_evidence_find(const nx_evidence_list *list, const char *source)
{
    size_t i;

    if (list == NULL || source == NULL) {
        return NULL;
    }
    for (i = 0; i < list->count; i++) {
        if (list->items[i].source != NULL && strcmp(list->items[i].source, source) == 0) {
            return &list->items[i];
        }
    }
    return NULL;
}

size_t nx_evidence_count_status(const nx_evidence_list *list, nx_status status)
{
    size_t i;
    size_t count = 0;

    if (list == NULL) {
        return 0;
    }
    for (i = 0; i < list->count; i++) {
        if (list->items[i].status == status) {
            count++;
        }
    }
    return count;
}

nx_confidence nx_evidence_max_confidence(const nx_evidence_list *list, nx_status status)
{
    size_t i;
    nx_confidence best = NX_CONFIDENCE_NONE;

    if (list == NULL) {
        return best;
    }
    for (i = 0; i < list->count; i++) {
        if (list->items[i].status == status && list->items[i].confidence > best) {
            best = list->items[i].confidence;
        }
    }
    return best;
}
