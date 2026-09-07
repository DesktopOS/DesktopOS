#!/usr/bin/env python3
"""Turns ports/freetype/modules.cfg into FreeType's source list.

Derived from upstream's configuration rather than transcribed, for the reason tools/capnp-sources.py
reads capnproto's CMakeLists and tools/mlibc-sources.py reads mlibc's meson: a list written out by
hand is a list that is quietly wrong one submodule bump later. What is ours is the configuration --
ports/freetype/modules.cfg, which says which modules exist -- and what is upstream's is both the
parser that reads it and the naming rules that turn a module into a file.

builds/meson/parse_modules_cfg.py is called through its own command line rather than imported, so a
change to how it works internally is not a change to this. The same script writes ftmodule.h, from
the same file, so the module table and the source list cannot disagree about what was built.

Three name mappings and four fixed files are all that upstream's meson.build adds on top of the
parser, and they are repeated here:

    <module>/<module>.c   every module but the four exceptions below
    cid/type1cid.c        the module is named for the format, the file for the format's parent
    winfonts/winfnt.c     the same, the other way round
    cache/ftcache.c       the aux modules that predate the naming rule carry an ft prefix
    gzip/ftgzip.c
    lzw/ftlzw.c
    bzip2/ftbzip2.c       upstream handles this one through a build option instead

    base/ftbase.c         the object every module is registered against
    base/ftinit.c         FT_Init_FreeType, which walks the table ftmodule.h declares
    base/ftsystem.c       the ANSI memory manager and stream, over malloc and stdio
    base/ftdebug.c        FT_Message and FT_Panic, near empty without a debug level

builds/unix/ftsystem.c is the one upstream would choose here, and it is deliberately not taken: it
maps a font file with mmap of its own, and library/font/catalog.cpp already maps the file and hands
the bytes to FT_New_Memory_Face. Two mappings of the same file is one more than the number wanted.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys

# What upstream's meson.build calls the file inside a module directory, where it is not the module's
# own name. See the module docstring.
RENAMED = {
    "cid": "type1cid",
    "winfonts": "winfnt",
    "cache": "ftcache",
    "gzip": "ftgzip",
    "lzw": "ftlzw",
    "bzip2": "ftbzip2",
}

# Compiled whatever modules.cfg says, because none of them is a module.
BASE = [
    "src/base/ftbase.c",
    "src/base/ftinit.c",
    "src/base/ftsystem.c",
    "src/base/ftdebug.c",
]


def parse(root: str, config: str, form: str) -> list[str]:
    """Asks upstream's parser for one of the lists it knows how to produce."""
    script = os.path.join(root, "builds", "meson", "parse_modules_cfg.py")
    if not os.path.isfile(script):
        sys.exit(f"freetype-sources: {script} is missing; is the submodule populated?")

    finished = subprocess.run(
        [sys.executable, script, f"--format={form}", config],
        capture_output=True,
        text=True,
    )
    if finished.returncode != 0:
        sys.exit(f"freetype-sources: parse_modules_cfg.py --format={form} failed:\n{finished.stderr}")

    return finished.stdout.split()


def sources(root: str, config: str) -> list[str]:
    found = list(BASE)

    for module in parse(root, config, "main-modules") + parse(root, config, "aux-modules"):
        found.append(f"src/{module}/{RENAMED.get(module, module)}.c")

    for extension in parse(root, config, "base-extensions-list"):
        found.append(f"src/base/{extension}")

    return found


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, help="The freetype submodule.")
    parser.add_argument("--config", required=True, help="This tree's modules.cfg.")
    arguments = parser.parse_args()

    found = sources(arguments.root, arguments.config)

    # A path the submodule does not have is a naming rule that changed under us, and it would
    # otherwise surface as a wall of "file not found" from meson's files().
    for path in found:
        if not os.path.isfile(os.path.join(arguments.root, path)):
            sys.exit(f"freetype-sources: {path} is not in {arguments.root}")

    print("\n".join(found))


if __name__ == "__main__":
    main()
