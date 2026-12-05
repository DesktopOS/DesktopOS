#!/usr/bin/env python3
"""Print the C++ sources in one of the literal lists of the pinned ICU's sources.gni.

    icu-sources.py <icu checkout> <list name>

Chromium's ICU keeps its sources in GN lists; reading them rather than transcribing them keeps a
submodule update from drifting silently. See ports/icu/README.md.
"""

import pathlib
import re
import sys

root = pathlib.Path(sys.argv[1])
name = sys.argv[2]
text = (root / "sources.gni").read_text()
match = re.search(r"^" + name + r"\s*=\s*\[([^\]]*)\]", text, re.M)
if not match:
    raise SystemExit(f"Missing literal source list: {name}")
body = re.sub(r"#[^\n]*", "", match[1])
entries = re.findall(r'"([^"\n]+)"', body)
if re.sub(r'"[^"\n]+"|,|\s+', "", body):
    raise SystemExit(f"Non-literal source list: {name}")
for entry in entries:
    if not (root / entry).is_file():
        raise SystemExit(f"Missing source: {entry}")
    if entry.endswith(".cpp"):
        print(root / entry)
