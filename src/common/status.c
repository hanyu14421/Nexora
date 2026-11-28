#include "nexora/common/status.h"

const char *nx_status_name(nx_status status)
{
    switch (status) {
    case NX_STATUS_DETECTED:
        return "detected";
    case NX_STATUS_NOT_DETECTED:
        return "not-detected";
    case NX_STATUS_UNKNOWN:
        return "unknown";
    case NX_STATUS_INACCESSIBLE:
        return "inaccessible";
    case NX_STATUS_ERROR:
        return "error";
    default:
        return "invalid-status";
    }
}

const char *nx_confidence_name(nx_confidence confidence)
{
    switch (confidence) {
    case NX_CONFIDENCE_NONE:
        return "none";
    case NX_CONFIDENCE_LOW:
        return "low";
    case NX_CONFIDENCE_MEDIUM:
        return "medium";
    case NX_CONFIDENCE_HIGH:
        return "high";
    default:
        return "invalid-confidence";
    }
}

bool nx_status_is_conclusive(nx_status status)
{
    return status == NX_STATUS_DETECTED || status == NX_STATUS_NOT_DETECTED;
}

unsigned nx_status_weight(nx_status status)
{
    switch (status) {
    case NX_STATUS_DETECTED:
        return 2u;
    case NX_STATUS_NOT_DETECTED:
        return 1u;
    default:
        return 0u;
    }
}
