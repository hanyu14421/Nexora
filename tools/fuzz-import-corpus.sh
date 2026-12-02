#!/usr/bin/env bash
# Import the latest Main corpus bundle into a Deep checkout. One-way only:
# this script never uploads, commits, or writes back to Main.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
run_id=""
bundle=""
repo=""

usage() {
    echo "usage: $0 --run-id RUN_ID [--repo OWNER/REPO] [--bundle-dir DIR]" >&2
}

while [ $# -gt 0 ]; do
    case "$1" in
        --run-id) run_id=$2; shift 2 ;;
        --repo) repo=$2; shift 2 ;;
        --bundle-dir) bundle=$2; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) usage; exit 2 ;;
    esac
done
if [ -z "$run_id" ] && [ -z "$bundle" ]; then
    usage
    exit 2
fi

tmp=""
cleanup() { [ -z "$tmp" ] || rm -rf "$tmp"; }
trap cleanup EXIT
if [ -z "$bundle" ]; then
    tmp=$(mktemp -d)
    args=(run download "$run_id" -n nexora-main-fuzz-corpus -D "$tmp")
    [ -z "$repo" ] || args+=(--repo "$repo")
    gh "${args[@]}"
    bundle="$tmp"
fi
test -f "$bundle/manifest.json"

python3 - "$root" "$bundle" <<'PY'
from hashlib import sha256
from pathlib import Path
import json
import shutil
import sys

root = Path(sys.argv[1])
bundle = Path(sys.argv[2])
manifest = json.loads((bundle / "manifest.json").read_text())
copied = 0
for entry in manifest["targets"]:
    target = entry["target"]
    corpus = entry["corpus"]
    source = bundle / "corpus" / target
    if not source.is_dir():
        continue
    dest = root / "fuzz" / "corpus" / corpus
    dest.mkdir(parents=True, exist_ok=True)
    for path in sorted(p for p in source.rglob("*") if p.is_file()):
        data = path.read_bytes()
        name = sha256(data).hexdigest()
        out = dest / name
        if not out.exists():
            out.write_bytes(data)
            copied += 1
print(json.dumps({"targets": len(manifest["targets"]), "new_seeds": copied}))
PY
