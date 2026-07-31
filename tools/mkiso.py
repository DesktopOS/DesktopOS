#!/usr/bin/env python3
"""Stage the built system and produce a bootable GRUB ISO.

`qemu -kernel` cannot boot this kernel: kernel/boot/main.cpp emits only a
Multiboot2 header and QEMU's -kernel loader implements Multiboot1 only. So the
run target needs a real bootable medium.

The staged layout matches the paths in binaries/boot/grub/grub.cfg, which is
reused verbatim so the ISO boots the identical kernel+modules configuration as
the existing hd.img:

    <staging>/boot/grub/grub.cfg
    <staging>/Configuration/DriverDatabase.json
    <staging>/Desktop/System/Kernel
    <staging>/Desktop/Drivers/{Acpi,Console,Pci,Vga}

On macOS, Homebrew ships GRUB as i686-elf-grub, whose i386-pc platform modules
live under <prefix>/lib/i686-elf/grub/i386-pc rather than the <prefix>/lib/grub
location grub-mkrescue probes by default, so -d has to be passed explicitly.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys

MKRESCUE_NAMES = [
    "grub-mkrescue",
    "grub2-mkrescue",
    "i686-elf-grub-mkrescue",
    "i386-elf-grub-mkrescue",
    "x86_64-elf-grub-mkrescue",
]


def find_mkrescue() -> str:
    for name in MKRESCUE_NAMES:
        path = shutil.which(name)
        if path:
            return path
    sys.stderr.write(
        "mkiso: no grub-mkrescue found (looked for: %s).\n"
        "Install it with:  brew install i686-elf-grub\n" % ", ".join(MKRESCUE_NAMES)
    )
    raise SystemExit(1)


def find_module_dir(mkrescue: str) -> str | None:
    """Locate the i386-pc platform module directory for this GRUB install."""
    # <prefix>/bin/<tool>  ->  <prefix>
    prefix = os.path.dirname(os.path.dirname(os.path.realpath(mkrescue)))
    candidates = []
    lib = os.path.join(prefix, "lib")
    if os.path.isdir(lib):
        # Homebrew's cross GRUBs nest an extra target triple: lib/i686-elf/grub.
        for entry in sorted(os.listdir(lib)):
            candidates.append(os.path.join(lib, entry, "grub", "i386-pc"))
        candidates.append(os.path.join(lib, "grub", "i386-pc"))
    for candidate in candidates:
        if os.path.isdir(candidate):
            return candidate
    return None


def stage(options: argparse.Namespace) -> None:
    staging = options.staging
    if os.path.isdir(staging):
        shutil.rmtree(staging)

    layout = {
        os.path.join("boot", "grub", "grub.cfg"): options.grub_cfg,
        os.path.join("Configuration", "DriverDatabase.json"): options.driver_database,
        os.path.join("Desktop", "System", "Kernel"): options.kernel,
    }
    for driver in options.drivers:
        layout[os.path.join("Desktop", "Drivers", os.path.basename(driver))] = driver

    for relative, source in layout.items():
        if not os.path.isfile(source):
            sys.stderr.write("mkiso: missing input: %s\n" % source)
            raise SystemExit(1)
        destination = os.path.join(staging, relative)
        os.makedirs(os.path.dirname(destination), exist_ok=True)
        shutil.copy2(source, destination)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, help="ISO to produce")
    parser.add_argument("--staging", required=True, help="staging directory")
    parser.add_argument("--grub-cfg", required=True)
    parser.add_argument("--driver-database", required=True)
    parser.add_argument("--kernel", required=True)
    parser.add_argument("--drivers", nargs="*", default=[])
    options = parser.parse_args()

    stage(options)

    mkrescue = find_mkrescue()
    command = [mkrescue, "-o", options.output]

    module_dir = find_module_dir(mkrescue)
    if module_dir:
        command += ["-d", module_dir]

    command.append(options.staging)

    result = subprocess.run(command)
    if result.returncode != 0:
        sys.stderr.write(
            "mkiso: %s failed with exit code %d\n"
            % (os.path.basename(mkrescue), result.returncode)
        )
        if not module_dir:
            sys.stderr.write(
                "mkiso: no i386-pc module directory was found for this GRUB "
                "install, which is the usual cause.\n"
            )
        return result.returncode

    return 0


if __name__ == "__main__":
    sys.exit(main())
