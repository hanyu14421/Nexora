#!/usr/bin/env bash
# Enforce the architecture rule for the Service Manager core:
#   * include/nexora/core and src/core may only touch the core facade and the
#     generic common headers;
#   * no detection headers, no pid1 headers, no filesystem probing;
#   * the detection import is allowed exclusively in the adapter layer.
set -euo pipefail

status=0

for file in include/nexora/core/*.h src/core/*.c; do
    if grep -nE '#include[[:space:]]*"(nexora/(environment|pid1)/|nexora/common/(io|evidence)\.h)' "$file"; then
        echo "FAIL: $file includes detection-layer headers" >&2
        status=1
    fi
    if grep -nE '\b(open|fopen|read|pread|access|opendir|readlink)[[:space:]]*\(' "$file"; then
        echo "FAIL: $file performs filesystem access directly" >&2
        status=1
    fi
done

if grep -rn "nexora/environment/detect.h" include/nexora/core src/core 2>/dev/null; then
    echo "FAIL: core references the detection entry point" >&2
    status=1
fi

if [ "$status" -eq 0 ]; then
    echo "core boundary check passed"
fi
exit "$status"
