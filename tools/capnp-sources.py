#!/usr/bin/env python3
"""Extracts Cap'n Proto's source lists from its own CMakeLists.

Read out of upstream's build definition for the reason tools/mlibc-sources.py reads mlibc's and
tools/compiler-rt-sources.py reads compiler-rt's: the lists change between releases, and a submodule
bump should pick that up rather than leave a transcribed copy quietly wrong.

Only the CAPNP_LITE configuration is produced -- the `set(*_sources_lite ...)` blocks, without the
`_heavy` ones that follow them. Lite is the serialization-only profile: no RPC, no dynamic API, no
schema loader, and on the kj side no filesystem and no parser. That is exactly what this tree wants,
because the RPC layer above these is its own and the kernel's handles are its capabilities.

Three of the lite sources are dropped on top of that, and each is dropped because nothing here calls
it rather than because it fails to build:

    main.c++           kj::MainBuilder, a command line framework for kj's own tools. Wants getenv.
    test-helpers.c++   the kj test framework. Wants fork, waitpid and strsignal.
    thread.c++         kj::Thread. Wants the pthread_* family; this tree starts threads through
                       threadCreate and has no reason to grow a second way.

What survives needs mmap, clock_gettime and writev, which mlibc answers from the VmMap and ClockGet
sysdeps and from a fallback loop over Write. kj/exception.c++ also names sigaction, sigaltstack and
strsignal, but only inside printStackTraceOnCrash and resetCrashHandlers -- both opt-in, neither
called here, and both collected by --gc-sections before the link asks for the symbols.

This is a parser for the literal `set(NAME ...)` blocks capnproto actually uses, not for the CMake
language. A name it cannot resolve is a hard error: guessing would produce a library that links and
is missing pieces.
"""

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
