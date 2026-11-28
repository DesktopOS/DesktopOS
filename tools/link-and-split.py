#!/usr/bin/env python3
"""Link ELF images directly with ld.lld and split debug data into companion .dbg files.
Kernel, program and shared styles select objcopy sequences; linker arguments
determine the image type and dependencies. Stripping preserves dynamic symbols
and, for the tree's own images, the names of functions, and adds a GNU debug link."""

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


def function_names(objcopy: str, image: str, listing: str) -> None:
    """Writes the names of the functions `image` defines to `listing`, one a line, for objcopy's --keep-symbols."""
    nm = os.path.join(os.path.dirname(objcopy), "llvm-nm")
    result = subprocess.run([nm, "--defined-only", image], capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise SystemExit(f"link-and-split: listing the functions of {image} failed")
    names = set()
    for line in result.stdout.splitlines():
        fields = line.split()
        if len(fields) == 3 and fields[1] in "tTwW":
            names.add(fields[2])
    with open(listing, "w") as file:
        file.writelines(name + "\n" for name in sorted(names))


def check_relative_only(objcopy: str, image: str) -> None:
    """Refuses a kernel holding any relocation but a relative one. Boot relocates the kernel itself by
    adding its slide to the words those name (kernel/layout.md), and would leave any other kind, such as a
    symbol bound at run time, holding its value at the link address."""
    readelf = os.path.join(os.path.dirname(objcopy), "llvm-readelf")
    result = subprocess.run([readelf, "--relocations", "--wide", image], capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise SystemExit(f"link-and-split: listing the relocations of {image} failed")
    kinds = {word for line in result.stdout.splitlines() for word in line.split() if word.startswith("R_")}
    others = sorted(kind for kind in kinds if not kind.endswith("_RELATIVE"))
    if others:
        os.unlink(image)
        raise SystemExit(
            f"link-and-split: {image} needs relocations boot does not apply ({', '.join(others)}); "
            "something refers to a symbol the link left unresolved, or a weak one"
        )


def link_and_split(
    ld: str,
    objcopy: str,
    output: str,
    debug_output: str,
    style: str,
    ld_args: list[str],
    driver: bool = False,
    function_symbols: bool = True,
) -> None:
    """Links `ld_args` into `output` and moves its debug data into `debug_output`. The SDK's
    compiler driver imports this, so its images are linked the way the tree's are; `driver` says
    `ld` is a compiler driver rather than ld.lld itself.

    `function_symbols` keeps the names and extents of the functions an image defines, static ones
    included, in its symbol table, which the crash reporter names a crash's frames by on the machine
    (services/crashreporter.md#naming-frames)."""
    for path in (output, debug_output):
        directory = os.path.dirname(path)
        if directory:
            os.makedirs(directory, exist_ok=True)

    # The Loader binds every symbol before a program runs, so the PLT's slots need not stay
    # writable afterward: -z now puts .got.plt inside PT_GNU_RELRO, which the Loader protects
    # read-only. The tree runs ld.lld directly, which the desktopos driver's own default does not
    # reach; the SDK runs the driver, which takes the option in the same form and is given it
    # twice, harmlessly.
    #
    # Every image carries a build ID, which a crash report records for each object, so what reads
    # it can tell whether a file is the one that ran.
    #
    # Relative relocations are packed as DT_RELR, a word per run of them rather than 24 bytes each,
    # which the Loader reads (library/loader.md#image-placement-and-relocation): Chromium's 1.01
    # million took 24.7 MB of RELA, all read from the disk at its first launch after boot.
    if style != "kernel":
        build_id = "-Wl,--build-id=sha1" if driver else "--build-id=sha1"
        ld_args = ["-z", "now", "-z", "pack-relative-relocs", build_id, *ld_args]

    run([ld, *ld_args, "-o", output])
    if style == "kernel":
        check_relative_only(objcopy, output)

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
        kept = []
        if function_symbols:
            listing = debug_output + ".functions"
            function_names(objcopy, output, listing)
            kept = ["--keep-symbols=" + listing]
        run([objcopy, "--strip-debug", "--strip-unneeded", *kept, output])
        if function_symbols:
            os.unlink(listing)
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
