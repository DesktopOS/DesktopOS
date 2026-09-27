#!/usr/bin/env python3
"""Write a disk image as a RAM disk file for the PC's EFI loader.
The file is the image with its trailing zeros removed, then a 16-byte trailer:
DTOPRAMD and the image's full size as a 64-bit little-endian integer. The loader
restores the zeros, so empty space is not carried over the network.
See RamDiskTrailer in kernel/machine/pc/include/machine/boot_info.h."""

from __future__ import annotations

import argparse
import struct
import sys

MAGIC = b"DTOPRAMD"
BLOCK = 512


def ram_disk(image: bytes) -> bytes:
    """The RAM disk file for `image`."""
    if not image or len(image) % BLOCK:
        raise ValueError(f"an image of {len(image)} bytes is not a whole number of {BLOCK}-byte blocks")

    return image.rstrip(b"\0") + MAGIC + struct.pack("<Q", len(image))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True)
    parser.add_argument("image")
    arguments = parser.parse_args()

    with open(arguments.image, "rb") as source:
        image = source.read()

    try:
        contents = ram_disk(image)
    except ValueError as error:
        print(f"mkramdisk: {arguments.image}: {error}", file=sys.stderr)
        return 1

    with open(arguments.output, "wb") as into:
        into.write(contents)

    return 0


if __name__ == "__main__":
    sys.exit(main())
