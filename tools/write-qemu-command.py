#!/usr/bin/env python3
"""Write the build's QEMU arguments to a file, one unquoted argument per line.
tools/run.py runs them from a mode's directory under out/, which they name the media relative to."""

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
