#!/usr/bin/env python3
"""Write a raw disk image whose every sector says which sector it is.

There is no filesystem yet, so a disk exists to be read rather than to hold anything. What a block
driver has to be checked against is that the bytes at a sector are the bytes that were written to
that sector -- not merely that some bytes came back -- and an image where every sector is different
and every sector says its own number is what makes an off-by-one visible instead of plausible.

Each sector is:

    offset 0    the eight bytes "DTOPDISK"
    offset 8    the sector number, 64-bit little endian
    offset 16   the rest of the sector, every byte the low eight bits of the sector number

So a driver that reads the sector next to the one it was asked for comes back with the wrong number
in the header and the wrong fill, and a driver that reads the right sector at the wrong offset
within it comes back with the magic in the wrong place.
"""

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
