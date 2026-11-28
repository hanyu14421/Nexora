#!/usr/bin/env bash
# Enforce the repository rule: no hand written source file above 600 physical
# lines (code + comments + blank lines). Applies to the whole repository, not
# just this feature. Generated files would be listed in GENERATED below and
# must be justified in review; there are none today.
set -euo pipefail

LIMIT=600
status=0

files=$(git ls-files '*.c' '*.h' | sort)
if [ -z "$files" ]; then
    echo "no tracked C sources found" >&2
    exit 1
fi

while IFS= read -r file; do
    lines=$(awk 'END { print NR }' "$file")
    if [ "$lines" -gt "$LIMIT" ]; then
        echo "FAIL: $file has $lines lines (limit $LIMIT)" >&2
        status=1
    fi
done <<< "$files"

if [ "$status" -eq 0 ]; then
    echo "file size check passed (limit $LIMIT lines)"
fi
exit "$status"
