#include "manager_internal.h"

#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t i;

    for (i = 0; i + 5u < size; i += 6u) {
        nx_unit unit;
        unsigned count = data[i + 4u];
        uint64_t window_start = (uint64_t)data[i + 3u] * 100u;
        uint64_t now = (uint64_t)data[i + 2u] * 100u;
        unsigned expected_count = count;
        uint64_t expected_start = window_start;
        uint64_t window;
        bool expected_budget;
        bool actual_budget;
        bool failed;
        bool expected_policy;
        bool actual_policy;
        int exit_code = (int)(int8_t)data[i];
        int signal = (int)(data[i + 1u] % 8u);

        nx_unit_init(&unit);
        unit.restart = (nx_restart_policy)(data[i] % 5u);
        unit.start_limit_burst = data[i + 5u];
        unit.start_limit_interval_sec = data[i + 3u];

        failed = signal != 0 || exit_code != 0;
        expected_policy = unit.restart == NX_RESTART_ALWAYS ||
                          (unit.restart == NX_RESTART_ON_FAILURE && failed);
        actual_policy = nx_mgr_restart_policy_matches(&unit, exit_code, signal);
        if (actual_policy != expected_policy) __builtin_trap();

        window = (uint64_t)unit.start_limit_interval_sec * 1000u;
        if (window == 0 || expected_start == 0 || now < expected_start ||
            now - expected_start > window) {
            expected_start = now;
            expected_count = 0;
        }
        expected_count++;
        expected_budget = unit.start_limit_burst == 0 ||
                          expected_count <= unit.start_limit_burst;

        actual_budget = nx_mgr_restart_budget_take(&unit, &count, &window_start, now);
        if (actual_budget != expected_budget || count != expected_count ||
            window_start != expected_start) __builtin_trap();
    }
    return 0;
}
