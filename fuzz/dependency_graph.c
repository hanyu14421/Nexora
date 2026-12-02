#include "nexora/service/dependency.h"
#include "nexora/config/unit.h"

#include <assert.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Build malformed public unit arrays and exercise both dependency-plan
 * entry points. Counts above the array capacity are written only into the
 * count field, so the API must reject them before reading past the array. */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void set_count(size_t *count, char names[][NX_UNIT_NAME_MAX], unsigned raw,
                      size_t unit_count, bool empty_name)
{
    size_t wanted = (size_t)(raw % 10u);
    size_t stored;

    *count = wanted;
    stored = wanted > NX_UNIT_DEPS_MAX ? NX_UNIT_DEPS_MAX : wanted;
    for (size_t i = 0; i < stored; i++) {
        if (empty_name && i == 0u) {
            names[i][0] = '\0';
        } else {
            (void)snprintf(names[i], NX_UNIT_NAME_MAX, "u%zu", i % unit_count);
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    nx_unit units[NX_UNIT_MAX];
    nx_start_plan plan;
    nx_unit_diag diag;
    size_t unit_count;
    size_t pos = 0;
    size_t target;

    if (size == 0u) return 0;
    unit_count = 1u + (size_t)(data[0] % 8u);
    if (unit_count > NX_UNIT_MAX) return 0;
    for (size_t i = 0; i < unit_count; i++) {
        nx_unit_init(&units[i]);
        (void)snprintf(units[i].name, sizeof(units[i].name), "u%zu", i);
    }
    pos = 1u;
    for (size_t i = 0; i < unit_count; i++) {
        unsigned raw[5] = {0, 0, 0, 0, 0};
        for (size_t j = 0; j < 5u && pos < size; j++) raw[j] = data[pos++];
        set_count(&units[i].requires_count, units[i].requires, raw[0], unit_count,
                  (raw[0] & 0x80u) != 0u);
        set_count(&units[i].wants_count, units[i].wants, raw[1], unit_count,
                  (raw[1] & 0x80u) != 0u);
        set_count(&units[i].after_count, units[i].after, raw[2], unit_count,
                  (raw[2] & 0x80u) != 0u);
        set_count(&units[i].before_count, units[i].before, raw[3], unit_count,
                  (raw[3] & 0x80u) != 0u);
        set_count(&units[i].conflicts_count, units[i].conflicts, raw[4], unit_count,
                  (raw[4] & 0x80u) != 0u);
    }

    memset(&plan, 0, sizeof(plan));
    memset(&diag, 0, sizeof(diag));
    if (nx_dependency_plan(units, unit_count, NULL, &plan, &diag) == NX_OK) {
        assert(plan.count <= NX_UNIT_MAX);
        for (size_t i = 0; i < plan.count; i++) {
            assert(plan.entries[i].index < unit_count);
            assert(plan.entries[i].level < NX_UNIT_MAX);
        }
    }

    target = size > pos ? (size_t)(data[pos] % unit_count) : 0u;
    memset(&plan, 0, sizeof(plan));
    memset(&diag, 0, sizeof(diag));
    if (nx_dependency_plan_from_index(units, unit_count, target, &plan, &diag) == NX_OK) {
        assert(plan.count <= NX_UNIT_MAX);
        for (size_t i = 0; i < plan.count; i++) assert(plan.entries[i].index < unit_count);
    }
    return 0;
}
