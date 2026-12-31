#!/usr/bin/env python3
"""Compile and link the EFI boot loader, which is a PE32+ image rather than an ELF.
Meson supports one target triple per build directory, used by the kernel, so the
loader is built by explicit clang and lld-link invocations from a custom_target, as
tools/link-and-split.py does for the same reason."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile

# Firmware owns the extended processor state until the kernel is entered, so the loader uses only general registers.
COMPILE_FLAGS = [
    "-ffreestanding",
    "-fno-exceptions",
    "-fno-rtti",
    "-fno-stack-protector",
    "-fno-builtin",
    "-mgeneral-regs-only",
    "-std=c++20",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
]

# Each target's calling convention is UEFI's.
#
# The PC's loader runs inside firmware, which owns the stack it is called on. -mno-red-zone is required: an interrupt
# taken in firmware would overwrite the 128 bytes below the stack pointer that the System V ABI lets leaf functions
# use. ARM's, for Windows, leaves alone the register UEFI keeps for the firmware, x18. Its loads and stores are aligned,
# as they have to be wherever firmware maps memory as a device's.
ARCHITECTURE_FLAGS = {
    "x86_64": ["-target", "x86_64-unknown-windows-msvc", "-mno-red-zone", "-march=x86-64-v3"],
    "aarch64": ["-target", "aarch64-unknown-windows-msvc", "-march=armv8-a", "-mstrict-align"],
}

# /nodefaultlib because there is no C runtime to link against, and the subsystem is what makes the
# firmware willing to run the result.
LINK_FLAGS = [
    "-subsystem:efi_application",
    "-entry:efi_main",
    "-nodefaultlib",
]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, choices=ARCHITECTURE_FLAGS, help="the machine to build for")
    parser.add_argument("--clang", required=True, help="the C++ compiler to build with")
    parser.add_argument("--link", required=True, help="the lld-link beside it")
    parser.add_argument("--include", action="append", default=[], help="an include directory")
    parser.add_argument("--embed", action="append", default=[], help="a directory #embed searches")
    parser.add_argument("--output", required=True, help="the PE image to produce")
    parser.add_argument("sources", nargs="+", help="the loader's translation units")
    arguments = parser.parse_args()

    includes = [f"-I{path}" for path in arguments.include]
    includes += [f"--embed-dir={path}" for path in arguments.embed]
    with tempfile.TemporaryDirectory(prefix="desktop-efi-") as work:
        objects = []
        for source in arguments.sources:
            obj = os.path.join(work, os.path.basename(source) + ".obj")
            objects.append(obj)
            flags = ARCHITECTURE_FLAGS[arguments.arch] + COMPILE_FLAGS
            command = [arguments.clang, *flags, *includes, "-c", source, "-o", obj]
            result = subprocess.run(command, check=False)
            if result.returncode:
                return result.returncode

        command = [arguments.link, *LINK_FLAGS, f"-out:{arguments.output}", *objects]
        return subprocess.run(command, check=False).returncode


if __name__ == "__main__":
    sys.exit(main())
