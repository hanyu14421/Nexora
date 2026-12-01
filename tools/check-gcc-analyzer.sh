#!/usr/bin/env bash
# Local GCC static-analysis gate. Production sources are compiled with
# -fanalyzer at -O2; `-Dnx_werror=true` turns every diagnostic into a
# build error. Tests are excluded on purpose: they contain fault-injection
# paths the analyzer cannot model, and this gate mirrors the policy in
# docs/static-analysis.md (Deep CI owns the clang-tidy counterpart).
set -euo pipefail
cd "$(dirname "$0")/.."
build=${1:-build-analyzer}
flags=(--buildtype=release -Dnx_werror=true -Dtests=false -Db_lto=false '-Dc_args=-O2 -fanalyzer')
if [ -f "$build/meson-private/coredata.dat" ]; then
    CC=${CC:-gcc} meson setup --reconfigure "$build" "${flags[@]}"
else
    CC=${CC:-gcc} meson setup "$build" "${flags[@]}"
fi
meson compile -C "$build" -j 2
echo "gcc -fanalyzer check passed"
