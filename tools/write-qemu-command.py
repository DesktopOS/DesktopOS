#!/usr/bin/env python3
"""Write the QEMU command line the build assembled, one argument per line.

The machine, the devices and the disks behind `ninja run` are decided in meson.build, and they are
long enough that a second copy of them drifts -- tools/qemu-debug.py is what that looks like. This
writes the assembled argv into the build directory instead, so a script that wants to run the same
machine with one thing changed reads it rather than rebuilding it.

Arguments are written one per line and are not quoted: a line is an argument whatever is in it,
spaces and all. Run them from the build directory, which is where ninja runs the same command.
"""

from __future__ import annotations

import sys


def main() -> int:
    if len(sys.argv) < 3:
        print("usage: write-qemu-command.py <output> <argument>...", file=sys.stderr)
        return 1

    output = sys.argv[1]
    with open(output, "w", encoding="utf-8") as into:
        for argument in sys.argv[2:]:
            into.write(argument + "\n")

    return 0


if __name__ == "__main__":
    sys.exit(main())
