#!/usr/bin/env python3
"""Assemble the disk: a master boot record, a boot partition, and the volumes behind it.

One file, and the same one everywhere. QEMU is given it as a drive, a PC boots it off a USB stick,
and a Raspberry Pi reads it off an SD card -- which is the whole point of collapsing what used to be
an ISO, a system volume and a scratch volume into a single artefact.

    LBA 0            the master boot record: GRUB's boot code and the partition table
    LBA 1..2047      GRUB's core image, in the gap every partitioning tool leaves in front of the
                     first partition
    partition 1      FAT32. What firmware reads before anything of ours runs: GRUB's modules and
                     grub.cfg and the kernel on a PC, and where config.txt and kernel8.img go on a
                     Pi. It is FAT because there is no arranging that away -- the Pi's boot ROM
                     reads FAT and nothing else, and a UEFI system partition is FAT by definition.
    partition 2      desktopfs. The system install, mounted read only at /Desktop.
    partition 3      desktopfs. Writable, mounted under /Volumes.

MBR rather than GPT for the reason services/volumes/volumes.cpp gives: the one thing that would
argue for GPT is UEFI, which this system does not boot through, and three partitions fit in four
slots.

The partition contents are built elsewhere and copied in whole -- tools/mkfatimage.py --bare and
tools/mkdesktopfs.py -- because what is in a volume is that format's business and what is on a disk
is this one's. See services/storage.md.
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from mkfatimage import PARTITION_TYPE_DESKTOPFS, PARTITION_TYPE_FAT32_LBA, SECTOR_SIZE, partitions

# Where the first partition begins, and so how much room is left in front of it for boot code. A
# megabyte is what every partitioning tool has used since about 2009: aligned to any erase block a
# device is likely to have, and far more than the fifty kilobytes GRUB's core image wants.
ALIGNMENT = 1024 * 1024

# Where GRUB's core image goes and how much of the gap it may use.
CORE_LBA = 1
CORE_LIMIT = ALIGNMENT - SECTOR_SIZE

# Within GRUB's boot sector: the sector its core image starts at, and the part of the record that
# belongs to whoever wrote the partition table rather than to GRUB.
BOOT_KERNEL_SECTOR = 0x5C
BOOT_TABLE_START = 0x1B8

# Within the first sector of the core image: the block list saying where the rest of it is. The
# defaults it is built with already say "the sector after this one" and the right load segment, so
# only the length has to be filled in -- which is true because the core image goes at LBA 1.
CORE_LIST_SECTOR = SECTOR_SIZE - 12
CORE_LIST_LENGTH = SECTOR_SIZE - 4

MKIMAGE_NAMES = [
    "grub-mkimage",
    "grub2-mkimage",
    "i686-elf-grub-mkimage",
    "i386-elf-grub-mkimage",
    "x86_64-elf-grub-mkimage",
]

# What the core image has to be able to do before it can read grub.cfg: reach the disk, understand
# the partition table, read the file system the boot partition holds, and run a configuration file.
# multiboot2 is what hands the kernel over; see binaries/boot/grub/grub.cfg.
GRUB_MODULES = [
    "biosdisk",
    "part_msdos",
    "fat",
    "multiboot2",
    "normal",
    "configfile",
    "echo",
    "test",
]


def rounded(value: int) -> int:
    return ((value + ALIGNMENT - 1) // ALIGNMENT) * ALIGNMENT


def find_mkimage() -> str:
    for name in MKIMAGE_NAMES:
        found = shutil.which(name)
        if found:
            return found

    sys.stderr.write("mkimage: no grub-mkimage on this machine.\n Install one with: brew install i686-elf-grub\n")
    raise SystemExit(1)


def module_directory(tool: str) -> str:
    """Where grub-mkimage's i386-pc modules are.

    Homebrew's cross GRUB nests a target triple where grub-mkimage expects <prefix>/lib/grub, which
    is the same wrinkle tools/mkiso.py works around for grub-mkrescue.
    """
    prefix = os.path.dirname(os.path.dirname(os.path.abspath(tool)))
    wanted = os.path.join("grub", "i386-pc")

    direct = os.path.join(prefix, "lib", wanted)
    if os.path.isdir(direct):
        return direct

    library = os.path.join(prefix, "lib")
    if os.path.isdir(library):
        for entry in sorted(os.listdir(library)):
            nested = os.path.join(library, entry, wanted)
            if os.path.isdir(nested):
                return nested

    sys.stderr.write(f"mkimage: no i386-pc modules under {prefix}\n")
    raise SystemExit(1)


def boot_code(prefix: str) -> tuple[bytes, bytes]:
    """GRUB's boot sector and core image, built to look for its configuration at `prefix`."""
    tool = find_mkimage()
    modules = module_directory(tool)

    with open(os.path.join(modules, "boot.img"), "rb") as handle:
        boot = bytearray(handle.read(SECTOR_SIZE))

    import tempfile

    with tempfile.TemporaryDirectory() as scratch:
        core_path = os.path.join(scratch, "core.img")
        command = [
            tool,
            "-O",
            "i386-pc",
            "-d",
            modules,
            "-p",
            prefix,
            "-o",
            core_path,
            *GRUB_MODULES,
        ]

        result = subprocess.run(command, capture_output=True)
        if result.returncode != 0:
            sys.stderr.write(f"mkimage: {' '.join(command)} failed:\n")
            sys.stderr.write(result.stderr.decode(errors="replace"))
            raise SystemExit(1)

        with open(core_path, "rb") as handle:
            core = bytearray(handle.read())

    if len(core) > CORE_LIMIT:
        sys.stderr.write(f"mkimage: GRUB's core image is {len(core)} bytes and the gap holds {CORE_LIMIT}\n")
        raise SystemExit(1)

    # Where the boot sector goes looking for the rest of it.
    boot[BOOT_KERNEL_SECTOR : BOOT_KERNEL_SECTOR + 8] = CORE_LBA.to_bytes(8, "little")

    # And how much of it there is. The sector it starts at and the segment it loads to are already
    # what the defaults say, which is only true because CORE_LBA is 1.
    core += bytes(-len(core) % SECTOR_SIZE)
    following = len(core) // SECTOR_SIZE - 1
    assert int.from_bytes(core[CORE_LIST_SECTOR : CORE_LIST_SECTOR + 8], "little") == CORE_LBA + 1
    core[CORE_LIST_LENGTH : CORE_LIST_LENGTH + 2] = following.to_bytes(2, "little")

    return bytes(boot), bytes(core)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", required=True, help="disk image to produce")
    parser.add_argument("--boot", required=True, help="the FAT volume that goes in partition one")
    parser.add_argument("--system", required=True, help="the desktopfs volume mounted at /Desktop")
    parser.add_argument("--scratch", required=True, help="the writable desktopfs volume")
    parser.add_argument(
        "--grub-prefix",
        default="(hd0,msdos1)/boot/grub",
        help="where GRUB's core image looks for its configuration (default: %(default)s)",
    )
    parser.add_argument(
        "--no-boot-code",
        action="store_true",
        help="leave the master boot record without GRUB, for a disk something else boots",
    )
    options = parser.parse_args()

    sources = [
        (options.boot, PARTITION_TYPE_FAT32_LBA, True),
        (options.system, PARTITION_TYPE_DESKTOPFS, False),
        (options.scratch, PARTITION_TYPE_DESKTOPFS, False),
    ]

    contents = []
    for path, kind, bootable in sources:
        if not os.path.isfile(path):
            sys.stderr.write(f"mkimage: missing input: {path}\n")
            return 1

        with open(path, "rb") as handle:
            data = handle.read()

        if len(data) % SECTOR_SIZE:
            sys.stderr.write(f"mkimage: {path} is not a whole number of sectors\n")
            return 1

        contents.append((data, kind, bootable))

    # Laid out one after another, each starting on a megabyte. Nothing here reads what is in them.
    table = []
    placed = []
    at = ALIGNMENT
    for data, kind, bootable in contents:
        table.append((at // SECTOR_SIZE, len(data) // SECTOR_SIZE, kind, bootable))
        placed.append((at, data))
        at = rounded(at + len(data))

    record = bytearray(partitions(table))

    if not options.no_boot_code:
        boot, core = boot_code(options.grub_prefix)

        # GRUB's code, with the table this wrote kept: everything from the disk signature on is
        # whoever partitioned the disk's, and grub-setup preserves it for the same reason.
        record[:BOOT_TABLE_START] = boot[:BOOT_TABLE_START]

    directory = os.path.dirname(options.output)
    if directory:
        os.makedirs(directory, exist_ok=True)

    with open(options.output, "wb") as handle:
        handle.truncate(0)
        handle.write(bytes(record))

        if not options.no_boot_code:
            handle.seek(CORE_LBA * SECTOR_SIZE)
            handle.write(core)

        for offset, data in placed:
            handle.seek(offset)
            handle.write(data)

        handle.truncate(at)

    return 0


if __name__ == "__main__":
    sys.exit(main())
