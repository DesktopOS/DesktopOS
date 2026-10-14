#!/usr/bin/env python3
"""Generate FreeType's source list from ports/freetype/modules.cfg.
Use upstream parse_modules_cfg.py for module selection and ftmodule.h generation,
then apply upstream filename mappings and required base sources.
Use the ANSI ftsystem.c; Skia hands FreeType font files it has mapped itself."""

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
