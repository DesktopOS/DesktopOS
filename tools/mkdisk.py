#!/usr/bin/env python3
"""The self-describing sector the image writers fill their --fixture files with.
Each sector contains DTOPDISK at offset 0, its 64-bit little-endian sector number
at offset 8, and the low byte of that number throughout the remaining bytes.
This detects wrong-sector and misaligned reads. Run as a command it writes an
image of them; tools/mkdesktopfs.py and tools/mkfatimage.py import sector()."""

from __future__ import annotations

import argparse
import struct
import sys

MAGIC = b"DTOPDISK"
SECTOR = 512


def sector(number: int) -> bytes:
    """One sector's contents."""
    header = MAGIC + struct.pack("<Q", number)
    return header + bytes([number & 0xFF]) * (SECTOR - len(header))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True)
    parser.add_argument(
        "--sectors",
        type=int,
        default=2048,
        help="how many 512-byte sectors the image holds (default: 2048, one megabyte)",
    )
    arguments = parser.parse_args()

    if arguments.sectors < 1:
        print("mkdisk: an image with no sectors is not a disk", file=sys.stderr)
        return 1

    with open(arguments.output, "wb") as handle:
        for number in range(arguments.sectors):
            handle.write(sector(number))

    return 0


if __name__ == "__main__":
    sys.exit(main())
