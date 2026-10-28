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


def link_and_split(ld: str, objcopy: str, output: str, debug_output: str, style: str, ld_args: list[str]) -> None:
    """Links `ld_args` into `output` and moves its debug data into `debug_output`. The SDK's
    compiler driver imports this, so its images are linked the way the tree's are."""
    for path in (output, debug_output):
        directory = os.path.dirname(path)
        if directory:
            os.makedirs(directory, exist_ok=True)

    # The Loader binds every symbol before a program runs, so the PLT's slots need not stay
    # writable afterward: -z now puts .got.plt inside PT_GNU_RELRO, which the Loader protects
    # read-only. The tree runs ld.lld directly, which the desktopos driver's own default does not
    # reach; the SDK runs the driver, which takes the option in the same form and is given it
    # twice, harmlessly.
    if style != "kernel":
        ld_args = ["-z", "now", *ld_args]

    run([ld, *ld_args, "-o", output])

    # objcopy embeds only the basename of the path given to --add-gnu-debuglink;
    # gdb then resolves it relative to the stripped binary.
    run([objcopy, "--only-keep-debug", output, debug_output])

    if style == "kernel":
        run(
            [
                objcopy,
                "--strip-debug",
                "--strip-unneeded",
                "--add-gnu-debuglink=" + debug_output,
                output,
            ]
        )
    else:
        run([objcopy, "--strip-debug", "--strip-unneeded", output])
        run(
            [
                objcopy,
                "--add-gnu-debuglink=" + debug_output,
                output,
            ]
        )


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

    link_and_split(options.ld, options.objcopy, options.output, options.debug_output, options.style, ld_args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
