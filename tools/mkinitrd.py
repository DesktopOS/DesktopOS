#!/usr/bin/env python3
"""Put RAM disks behind the boot archive, in the one ramdisk an ARM boot loader passes the kernel.
The file is the archive, then a page that lists the disks (DTOPDISK and each one's size as a 64-bit
little-endian integer, up to the first that is zero), then the disks, each starting on a page.
See RamDiskList in common-include/desktop/ram_disk.h."""

from __future__ import annotations

import argparse
import struct
import sys

MAGIC = b"DTOPDISK"
MOST_DISKS = 4
BLOCK = 512
PAGE = 4096


def pad(data: bytes) -> bytes:
    return data + b"\0" * (-len(data) % PAGE)


def initrd(archive: bytes, disks: list[bytes]) -> bytes:
    """The ramdisk holding `archive` and `disks`."""
    if len(disks) > MOST_DISKS:
        raise ValueError(f"{len(disks)} disks are more than the {MOST_DISKS} the kernel takes")
    for disk in disks:
        if not disk or len(disk) % BLOCK:
            raise ValueError(f"a disk of {len(disk)} bytes is not a whole number of {BLOCK}-byte blocks")

    sizes = struct.pack(f"<{len(disks)}Q", *(len(disk) for disk in disks))
    return b"".join(pad(part) for part in (archive, MAGIC + sizes, *disks))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True)
    parser.add_argument("archive")
    parser.add_argument("disks", nargs="+")
    arguments = parser.parse_args()

    parts = []
    for path in (arguments.archive, *arguments.disks):
        with open(path, "rb") as source:
            parts.append(source.read())

    try:
        contents = initrd(parts[0], parts[1:])
    except ValueError as error:
        print(f"mkinitrd: {error}", file=sys.stderr)
        return 1

    with open(arguments.output, "wb") as into:
        into.write(contents)

    return 0


if __name__ == "__main__":
    sys.exit(main())
