#!/usr/bin/env python3
"""Emit a GitHub Actions matrix from fuzz/targets.tsv."""
import json
import pathlib
import sys

root = pathlib.Path(__file__).resolve().parent.parent
entries = []
for line in (root / "fuzz" / "targets.tsv").read_text().splitlines():
    line = line.strip()
    if not line or line.startswith("#"):
        continue
    target, corpus, max_len = line.split("\t")
    entries.append({"target": target, "corpus": corpus, "max_len": int(max_len)})
json.dump({"include": entries}, sys.stdout)
print()
