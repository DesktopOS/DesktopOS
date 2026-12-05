#!/usr/bin/env python3
"""Generate SQLite's amalgamation and shell source with upstream's own build.

    sqlite-port.py SOURCE --version                      the release, such as 3.54.0
    sqlite-port.py SOURCE --make MAKE --host-cc CC --work DIRECTORY OUTPUT...

The second form runs upstream's configure-free Makefile.linux-generic, which includes main.mk, in
DIRECTORY with the build machine's compiler, CC, whose words are separated by semicolons. It builds
upstream's host tools (jimsh, lemon, mkkeywordhash), generates sqlite3.c, sqlite3.h, sqlite3ext.h
and shell.c, and copies them to the OUTPUT paths, in that order. A generated file that matches its
output leaves the output alone, so a regeneration that changes nothing recompiles nothing. See
ports/sqlite/README.md.
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
from pathlib import Path

GENERATED = ("sqlite3.c", "sqlite3.h", "sqlite3ext.h", "shell.c")


def generate(root: Path, make: str, host_cc: str, work: Path, outputs: list[Path]) -> None:
    if len(outputs) != len(GENERATED):
        raise SystemExit(f"sqlite-port: expected outputs for {', '.join(GENERATED)}")
    if not (root / "main.mk").is_file():
        raise SystemExit(f"sqlite-port: {root} is not SQLite's source; initialize external/sqlite")

    work.mkdir(parents=True, exist_ok=True)
    command = [
        make,
        "--no-print-directory",
        "-C",
        str(work),
        "-f",
        str(root / "Makefile.linux-generic"),
        f"TOP={root}",
        # The compiler's command, which may start with a launcher such as ccache.
        f"B.cc={' '.join(host_cc.split(';'))}",
        *GENERATED,
    ]
    finished = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if finished.returncode:
        raise SystemExit(f"sqlite-port: {' '.join(command)} failed:\n{finished.stdout}")

    for name, output in zip(GENERATED, outputs):
        made = work / name
        if not output.exists() or output.read_bytes() != made.read_bytes():
            shutil.copyfile(made, output)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--version", action="store_true")
    parser.add_argument("--make")
    parser.add_argument("--host-cc")
    parser.add_argument("--work", type=Path)
    parser.add_argument("outputs", nargs="*", type=Path)
    arguments = parser.parse_args()
    root = arguments.source.resolve()

    if arguments.version:
        print((root / "VERSION").read_text().strip())
        return
    if not (arguments.make and arguments.host_cc and arguments.work):
        parser.error("generating needs --make, --host-cc and --work")
    generate(root, arguments.make, arguments.host_cc, arguments.work.resolve(), arguments.outputs)


if __name__ == "__main__":
    main()
