#!/usr/bin/env python3
"""Extract CAPNP_LITE source lists from upstream CMakeLists.
Exclude KJ's command-line, test and thread helpers. Parse literal set() blocks
and reject unresolved names; this is not a general CMake interpreter."""

from __future__ import annotations

import argparse
import os
import re
import sys

# The library each group belongs to, and the directory its sources are relative to.
GROUPS = {"kj": "kj_sources_lite", "capnp": "capnp_sources_lite"}

# Listed by upstream, built by nothing here. See the module docstring for why each goes.
DROPPED = {"main.c++", "test-helpers.c++", "thread.c++"}

SET_BLOCK = r"set\(\s*{name}\b(?P<body>.*?)\n\)"
SOURCE = re.compile(r"^\s*([A-Za-z0-9_/\.\+\-]+\.c\+\+)\s*$", re.M)


class ParseError(Exception):
    pass


def collect(root: str, group: str) -> list[str]:
    """The lite sources of one library, in the order upstream lists them."""
    directory = os.path.join(root, "c++", "src", group)
    path = os.path.join(directory, "CMakeLists.txt")
    with open(path) as handle:
        text = handle.read()

    name = GROUPS[group]
    match = re.search(SET_BLOCK.format(name=re.escape(name)), text, re.S)
    if not match:
        raise ParseError(f'{path} has no "set({name} ...)" block')

    found = SOURCE.findall(match.group("body"))
    if not found:
        raise ParseError(f'"set({name} ...)" listed no source files')

    kept = [source for source in found if source not in DROPPED]

    # A drop that stops matching is a drop that silently comes back, bringing the symbols it was
    # removed for with it.
    stale = DROPPED - set(found)
    if stale and group == "kj":
        raise ParseError("dropped but no longer listed: " + ", ".join(sorted(stale)))

    missing = [source for source in kept if not os.path.exists(os.path.join(directory, source))]
    if missing:
        raise ParseError("listed but not present: " + ", ".join(sorted(missing)))

    return kept


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, help="the capnproto submodule")
    parser.add_argument("--group", required=True, choices=sorted(GROUPS), help="which library")
    args = parser.parse_args()

    try:
        for name in collect(args.root, args.group):
            print(name)
    except (ParseError, OSError) as error:
        sys.stderr.write(f"capnp-sources: {error}\n")
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
