#!/usr/bin/env python3
"""Wrap the kernel ELF in an arm64 Linux boot-protocol image.
A loader of such images supplies the devicetree and the initrd's place in it, and puts the image at
any multiple of 2 MB. The ELF's physical addresses are offsets in the image, whose first page the
link leaves for the 64-byte header."""

import argparse
import pathlib
import struct
import sys

kArm64Magic = 0x644D5241

# ELF header and program header fields, by offset. A dependency-free reader is
# less code than explaining which Python ELF library the build now needs.
kEhdrEntry = 24
kEhdrPhoff = 32
kEhdrPhentsize = 54
kEhdrPhnum = 56

kPhdrType = 0
kPhdrPaddr = 24
kPhdrFilesz = 32
kPhdrMemsz = 40

kPtLoad = 1

# The header's flags: 4 KB pages, and an image that runs wherever a multiple of 2 MB puts it. Bit 0
# clear is little-endian.
kFlagPageSize4K = 1 << 1
kFlagAnywhere = 1 << 3

kHeaderSize = 64


def read_u16(image, offset):
    return struct.unpack_from("<H", image, offset)[0]


def read_u32(image, offset):
    return struct.unpack_from("<I", image, offset)[0]


def read_u64(image, offset):
    return struct.unpack_from("<Q", image, offset)[0]


def load_segments(image):
    """Every PT_LOAD, as (physical address, file offset, file size, memory size)."""
    phoff = read_u64(image, kEhdrPhoff)
    entsize = read_u16(image, kEhdrPhentsize)
    count = read_u16(image, kEhdrPhnum)

    segments = []
    for index in range(count):
        phdr = phoff + index * entsize
        if read_u32(image, phdr + kPhdrType) != kPtLoad:
            continue

        segments.append(
            (
                read_u64(image, phdr + kPhdrPaddr),
                read_u64(image, phdr + 8),
                read_u64(image, phdr + kPhdrFilesz),
                read_u64(image, phdr + kPhdrMemsz),
            )
        )

    return segments


def flatten(image, segments):
    """The boot image as memory would hold it, with nothing yet where the header goes."""
    flat = bytearray(max(address + memsz for address, _, _, memsz in segments))
    for address, offset, filesz, _ in segments:
        flat[address : address + filesz] = image[offset : offset + filesz]

    return flat


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", required=True, help="the kernel ELF to wrap")
    parser.add_argument("--output", required=True, help="the flat image to write")
    arguments = parser.parse_args()

    image = pathlib.Path(arguments.kernel).read_bytes()
    segments = load_segments(image)
    if not segments:
        sys.stderr.write("mkarm64image: the kernel has no loadable segments\n")
        return 1

    start = min(address for address, _, _, _ in segments)
    if start < kHeaderSize:
        sys.stderr.write(f"mkarm64image: the kernel starts at {start:#x}, which leaves no room for the boot header\n")
        return 1

    # The loader enters at the header, which branches to the ELF's entry point.
    entry = read_u64(image, kEhdrEntry)
    if entry % 4 or not (0 <= entry < (1 << 27)):
        sys.stderr.write(f"mkarm64image: the entry point at {entry:#x} is not reachable by a branch from the header\n")
        return 1

    flat = flatten(image, segments)
    branch = 0x14000000 | (entry // 4)
    nop = 0xD503201F

    header = struct.pack(
        "<IIQQQQQQII",
        branch,
        nop,
        0,  # text_offset, from the multiple of 2 MB
        len(flat),  # image_size, bss included
        kFlagPageSize4K | kFlagAnywhere,
        0,  # res2
        0,  # res3
        0,  # res4
        kArm64Magic,
        0,  # res5
    )

    assert len(header) == kHeaderSize
    flat[:kHeaderSize] = header

    pathlib.Path(arguments.output).write_bytes(flat)
    return 0


if __name__ == "__main__":
    sys.exit(main())
