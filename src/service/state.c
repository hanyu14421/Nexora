#include "nexora/service/state.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    nx_service_state state;
    nx_service_target target;
    uint64_t since_ms;
    char reason[NX_LIFECYCLE_REASON_MAX];
} lifecycle_impl;

_Static_assert(sizeof(lifecycle_impl) <= sizeof(nx_lifecycle),
               "increase NX_LIFECYCLE_STORAGE");

const char *nx_service_target_name(nx_service_target target)
{
    switch (target) {
    case NX_TARGET_STARTED:
        return "started";
    case NX_TARGET_STOPPED:
        return "stopped";
    case NX_TARGET_NONE:
    default:
        return "none";
    }
}

const char *nx_service_state_name(nx_service_state state)
{
    switch (state) {
    case NX_SERVICE_STOPPED:
        return "stopped";
    case NX_SERVICE_STARTING:
        return "starting";
    case NX_SERVICE_RUNNING:
        return "running";
    case NX_SERVICE_STOPPING:
        return "stopping";
    case NX_SERVICE_FAILED:
        return "failed";
    default:
        return "unknown";
    }
}

bool nx_service_transition_allowed(nx_service_state from, nx_service_state to)
{
    switch (from) {
    case NX_SERVICE_STOPPED:
        return to == NX_SERVICE_STARTING || to == NX_SERVICE_FAILED;
    case NX_SERVICE_STARTING:
        return to == NX_SERVICE_RUNNING || to == NX_SERVICE_STOPPED || to == NX_SERVICE_FAILED;
    case NX_SERVICE_RUNNING:
        return to == NX_SERVICE_STOPPING || to == NX_SERVICE_FAILED ||
               to == NX_SERVICE_STOPPED;
    case NX_SERVICE_STOPPING:
        return to == NX_SERVICE_STOPPED || to == NX_SERVICE_FAILED;
    case NX_SERVICE_FAILED:
        return to == NX_SERVICE_STARTING || to == NX_SERVICE_STOPPED ||
               to == NX_SERVICE_STOPPING;
    default:
        return false;
    }
}

bool nx_service_state_is_active(nx_service_state state)
{
    return state == NX_SERVICE_STARTING || state == NX_SERVICE_RUNNING ||
           state == NX_SERVICE_STOPPING;
}

static void read_life(const nx_lifecycle *life, lifecycle_impl *impl)
{
    memset(impl, 0, sizeof(*impl));
    if (life != NULL) {
        memcpy(impl, life->bytes, sizeof(*impl));
    }
}

static void write_life(nx_lifecycle *life, const lifecycle_impl *impl)
{
    memset(life, 0, sizeof(*life));
    memcpy(life->bytes, impl, sizeof(*impl));
}

static bool read_state(const nx_lifecycle *life, nx_service_state *state)
{
    lifecycle_impl impl;

    read_life(life, &impl);
    if (impl.state < NX_SERVICE_STOPPED || impl.state > NX_SERVICE_FAILED) {
        return false;
    }
    *state = impl.state;
    return true;
}

static void set_reason(char *dst, size_t cap, const char *reason)
{
    if (reason == NULL) {
        return;
    }
    (void)snprintf(dst, cap, "%s", reason);
}

void nx_lifecycle_init(nx_lifecycle *life, nx_service_state initial, uint64_t now_ms,
                       const char *reason)
{
    lifecycle_impl impl;

    if (life == NULL) {
        return;
    }
    memset(&impl, 0, sizeof(impl));
    impl.state = initial;
    impl.target = (initial == NX_SERVICE_STARTING || initial == NX_SERVICE_RUNNING ||
                   initial == NX_SERVICE_STOPPING)
                      ? NX_TARGET_STARTED
                      : NX_TARGET_STOPPED;
    impl.since_ms = now_ms;
    set_reason(impl.reason, sizeof(impl.reason), reason);
    write_life(life, &impl);
}

bool nx_lifecycle_transition(nx_lifecycle *life, nx_service_state to, uint64_t now_ms,
                             const char *reason)
{
    lifecycle_impl impl;

    if (life == NULL) {
        return false;
    }
    read_life(life, &impl);
    if (!nx_service_transition_allowed(impl.state, to)) {
        return false;
    }
    impl.state = to;
    impl.since_ms = now_ms;
    set_reason(impl.reason, sizeof(impl.reason), reason);
    write_life(life, &impl);
    return true;
}

void nx_lifecycle_note(nx_lifecycle *life, const char *reason)
{
    lifecycle_impl impl;

    if (life == NULL) {
        return;
    }
    read_life(life, &impl);
    set_reason(impl.reason, sizeof(impl.reason), reason);
    write_life(life, &impl);
}

bool nx_lifecycle_is(const nx_lifecycle *life, nx_service_state state)
{
    nx_service_state current;

    return read_state(life, &current) && current == state;
}

nx_service_state nx_lifecycle_state(const nx_lifecycle *life)
{
    nx_service_state state;

    return read_state(life, &state) ? state : NX_SERVICE_FAILED;
}

uint64_t nx_lifecycle_since(const nx_lifecycle *life)
{
    lifecycle_impl impl;

    read_life(life, &impl);
    return impl.since_ms;
}

nx_service_target nx_lifecycle_target(const nx_lifecycle *life)
{
    lifecycle_impl impl;

    read_life(life, &impl);
    if (impl.target < NX_TARGET_NONE || impl.target > NX_TARGET_STOPPED) {
        return NX_TARGET_NONE;
    }
    return impl.target;
}

void nx_lifecycle_set_target(nx_lifecycle *life, nx_service_target target)
{
    lifecycle_impl impl;

    if (life == NULL) {
        return;
    }
    read_life(life, &impl);
    if (target < NX_TARGET_NONE || target > NX_TARGET_STOPPED) {
        return;
    }
    impl.target = target;
    write_life(life, &impl);
}

bool nx_lifecycle_reason(const nx_lifecycle *life, char *out, size_t cap)
{
    lifecycle_impl impl;

    if (out == NULL || cap == 0) {
        return false;
    }
    read_life(life, &impl);
    (void)snprintf(out, cap, "%s", impl.reason);
    return true;
}
