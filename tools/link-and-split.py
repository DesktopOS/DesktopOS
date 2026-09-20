#!/usr/bin/env python3
"""Link ELF images directly with ld.lld and split debug data into companion .dbg files.
Kernel, program and shared styles select objcopy sequences; linker arguments
determine the image type and dependencies. Stripping preserves dynamic symbols
and adds a GNU debug link."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys


def run(command: list[str]) -> None:
    result = subprocess.run(command)
    if result.returncode != 0:
        sys.stderr.write(f"link-and-split: command failed ({result.returncode:d}): {' '.join(command)}\n")
        raise SystemExit(result.returncode)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ld", required=True)
    parser.add_argument("--objcopy", required=True)
    parser.add_argument("--output", required=True, help="linked binary")
    parser.add_argument("--debug-output", required=True, help=".dbg file to produce")
    parser.add_argument(
        "--style",
        choices=["kernel", "program", "shared"],
        required=True,
        help="which objcopy sequence to use",
    )
    parser.add_argument("args", nargs=argparse.REMAINDER, help="linker arguments (after --)")
    options = parser.parse_args()

    ld_args = options.args
    if ld_args and ld_args[0] == "--":
        ld_args = ld_args[1:]
    if not ld_args:
        parser.error("no linker arguments given")

    for path in (options.output, options.debug_output):
        directory = os.path.dirname(path)
        if directory:
            os.makedirs(directory, exist_ok=True)

    run([options.ld, *ld_args, "-o", options.output])

    # objcopy embeds only the basename of the path given to --add-gnu-debuglink;
    # gdb then resolves it relative to the stripped binary.
    run([options.objcopy, "--only-keep-debug", options.output, options.debug_output])

    if options.style == "kernel":
        run(
            [
                options.objcopy,
                "--strip-debug",
                "--strip-unneeded",
                "--add-gnu-debuglink=" + options.debug_output,
                options.output,
            ]
        )
    else:
        run([options.objcopy, "--strip-debug", "--strip-unneeded", options.output])
        run(
            [
                options.objcopy,
                "--add-gnu-debuglink=" + options.debug_output,
                options.output,
            ]
        )

    return 0


if __name__ == "__main__":
    sys.exit(main())
