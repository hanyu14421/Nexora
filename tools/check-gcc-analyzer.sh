#!/usr/bin/env bash
# Local GCC static-analysis gate. Production sources are compiled with
# -fanalyzer at -O2; NEXORA_WERROR turns every diagnostic into a build error.
# Tests are excluded on purpose: they contain fault-injection paths the
# analyzer cannot model, and this gate mirrors the policy in
# docs/static-analysis.md (Deep CI owns the clang-tidy counterpart).
set -euo pipefail
cd "$(dirname "$0")/.."
build=${1:-build-analyzer}
CC=${CC:-gcc} cmake -S . -B "$build" \
    -DCMAKE_BUILD_TYPE=Release \
    -DNEXORA_WERROR=ON \
    -DNEXORA_BUILD_TESTS=OFF \
    -DCMAKE_C_FLAGS="-O2 -fanalyzer"
cmake --build "$build" -j 2
echo "gcc -fanalyzer check passed"
