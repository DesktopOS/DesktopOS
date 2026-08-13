#!/usr/bin/env python3
"""Link an ELF image with ld.lld and split its debug info out.

Meson always links through the compiler driver, but on macOS Apple clang
targeting x86_64-pc-elf delegates linking to /usr/bin/gcc, which produces
Mach-O. So Meson never links anything here: compiled objects are collected into
static libraries and this script performs the real link.

The kernel style is what kernel/Makefile did:

  ld -z max-page-size=0x1000 -T link.ld --eh-frame-hdr <objects> -o Kernel
  objcopy --only-keep-debug Kernel Kernel.dbg
  objcopy --strip-debug --strip-unneeded --add-gnu-debuglink=Kernel.dbg Kernel

User programs came later and have no Makefile ancestor. They are statically
linked ET_EXEC images that import nothing, and the "program" style splits the
--add-gnu-debuglink out into an objcopy call of its own. The two sequences
differ only in call structure, not in effect.

The "shared" style is the program sequence applied to an ET_DYN image. It is
listed separately because what differs between a program and a shared object is
entirely in the linker arguments the caller passes -- -shared, -soname,
--version-script, and no image base -- and naming the style at the call site is
what makes that visible in the build file rather than inferred from the flags.
--strip-unneeded keeps the dynamic symbol table, which is what a shared object
is for; it removes .symtab, which the .dbg file beside it has.
"""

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
