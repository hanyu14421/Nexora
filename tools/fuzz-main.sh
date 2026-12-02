#!/usr/bin/env bash
# Run the short Main campaign. Default budget is 20 minutes per target.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
target="all"
seconds=1200
build_dir="$root/build-fuzz"
out_root="$root/evidence/fuzz-main"
binary_dir=""
configure=0

usage() {
    echo "usage: $0 [--target NAME|all] [--seconds N] [--build-dir DIR] [--out DIR] [--configure] [--binary-dir DIR]" >&2
}

while [ $# -gt 0 ]; do
    case "$1" in
        --target) target=$2; shift 2 ;;
        --seconds) seconds=$2; shift 2 ;;
        --build-dir) build_dir=$2; shift 2 ;;
        --out) out_root=$2; shift 2 ;;
        --configure) configure=1; shift ;;
        --binary-dir) binary_dir=$2; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) usage; exit 2 ;;
    esac
done

targets=()
corpora=()
maxlens=()
while IFS=$'\t' read -r name corpus max_len; do
    case "$name" in ''|'#'*) continue ;; esac
    targets+=("$name")
    corpora+=("$corpus")
    maxlens+=("$max_len")
done < "$root/fuzz/targets.tsv"

resolve_corpus() {
    local wanted=$1 i
    for i in "${!targets[@]}"; do
        if [ "${targets[$i]}" = "$wanted" ]; then
            echo "${corpora[$i]}"
            return 0
        fi
    done
    return 1
}

resolve_max_len() {
    local wanted=$1 i
    for i in "${!targets[@]}"; do
        if [ "${targets[$i]}" = "$wanted" ]; then
            echo "${maxlens[$i]}"
            return 0
        fi
    done
    return 1
}

run_target() {
    local name=$1 corpus max_len binary out
    corpus=$(resolve_corpus "$name") || { echo "unknown target: $name" >&2; return 2; }
    max_len=$(resolve_max_len "$name") || { echo "unknown target: $name" >&2; return 2; }
    if [ -n "$binary_dir" ]; then
        binary="$binary_dir/$name"
        [ -x "$binary" ] || { echo "missing prebuilt binary: $binary" >&2; return 2; }
    else
        if [ "$configure" = 1 ] || [ ! -f "$build_dir/build.ninja" ]; then
            CC=${FUZZ_CC:-clang} meson setup "$build_dir" \
                --buildtype=debug -Dtests=false -Dfuzzers=true \
                -Db_lto=false -Dnx_werror=true
            configure=0
        fi
        meson compile -C "$build_dir" "$name"
        binary="$build_dir/tests/fuzz/$name"
    fi
    out="$out_root/$name"
    mkdir -p "$out/corpus" "$out/artifacts"
    if [ -d "$root/fuzz/corpus/$corpus" ]; then
        cp -R "$root/fuzz/corpus/$corpus/." "$out/corpus/"
    fi
    {
        echo "commit=$(git -C "$root" rev-parse HEAD)"
        echo "target=$name"
        echo "corpus=$corpus"
        echo "mode=short-regression"
        echo "budget_seconds=$seconds"
        echo "max_len=$max_len"
        if [ -n "$binary_dir" ]; then
            echo "binary=prebuilt"
        else
            echo "clang=$(clang --version | head -n 1)"
        fi
        echo "kernel=$(uname -sr)"
    } > "$out/metadata.txt"
    ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=1:strict_string_checks=1} \
    UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1} \
        "$binary" "$out/corpus" \
        -max_len="$max_len" -timeout=5 -rss_limit_mb=2048 \
        -max_total_time="$seconds" -print_final_stats=1 \
        -artifact_prefix="$out/artifacts/"
}

if [ "$target" = all ]; then
    for name in "${targets[@]}"; do
        run_target "$name"
    done
else
    run_target "$target"
fi
