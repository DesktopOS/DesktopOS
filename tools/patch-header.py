#!/usr/bin/env python3
"""Patch a submodule's header into the build, at the path its includes name.
A build output cannot be in a directory of its own, but a header is found by the path an #include names, such as
pw_bluetooth_sapphire/internal/host/gap/low_energy_connection.h. This writes the patched header both as the output
meson tracks and beneath an include directory at that path, which the build puts ahead of the submodule's own, so
every file including the header, the submodule's and this tree's, sees the change. Used by
drivers/bluetooth/sapphire/meson.build."""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("header", type=Path, help="the submodule's header")
    parser.add_argument("patch", type=Path, help="the patch to apply to it")
    parser.add_argument("output", type=Path, help="the patched header, as the build tracks it")
    parser.add_argument("include", type=Path, help="the include directory to place it beneath")
    parser.add_argument("name", help="the path its includes name it by")
    arguments = parser.parse_args()

    applied = subprocess.run(
        ["patch", "-s", "-o", str(arguments.output), str(arguments.header), str(arguments.patch)], check=False
    )
    if applied.returncode:
        return applied.returncode
    placed = arguments.include / arguments.name
    placed.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(arguments.output, placed)
    return 0


if __name__ == "__main__":
    sys.exit(main())
