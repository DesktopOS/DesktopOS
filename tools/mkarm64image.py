#!/usr/bin/env python3
"""Wraps the kernel ELF in the arm64 Linux boot protocol's flat image.

The virt board's loader takes either an ELF or a flat image, and the two are not
equivalent.  Given an ELF it places each PT_LOAD at its p_paddr and branches to
e_entry with every register cleared: no devicetree pointer in x0, and none of
the Linux-specific fix-ups, which is where `linux,initrd-start` and
`linux,initrd-end` in /chosen would have come from.  So a kernel booted that way
can be given a ramdisk and has no way to find out where it is.

A flat image is what the architecture's own boot protocol describes, and taking
that path is what makes the loader hand over both.  The cost is sixty-four bytes
of header, which have to be the first bytes of the image because the loader
enters at exactly the address it placed them at.

Which is why the kernel is wrapped rather than rebuilt.  The ELF header and the
program headers are inside the kernel's first loadable segment -- the kernel
reads its own program headers out of memory, for the unwinder and for the memory
map it builds of itself -- so nothing else can be put in front of them without
moving them.  Instead the boot header goes at its own address, a megabyte below,
and the megabyte between the two is the padding this writes; the kernel's own
bytes land at exactly the physical address it was linked for, as though an ELF
loader had put them there.

The header is the arm64 image header from Documentation/arm64/booting.rst:

    0x00  code0        an executable instruction; the loader enters here
    0x04  code1        an executable instruction
    0x08  text_offset  where to load, as an offset from the base of RAM
    0x10  image_size   how much memory to reserve, including bss
    0x18  flags
    0x20  res2, res3, res4
    0x38  magic        "ARM\\x64"
    0x3c  res5

code0 is an unconditional branch to the kernel's own entry point, which is what
the padding is short enough to permit: a b reaches 128 MB and the distance here
is the padding plus the offset of _start within the image.  code1 is never
reached and is a nop.  Linux puts an EFI PE/COFF signature in code0 and the
branch in code1; there is no EFI here to want one.
"""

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


def flatten(image, segments, base):
    """The loadable bytes, as memory would hold them, from `base` upwards."""
    end = max(address + memsz for address, _, _, memsz in segments)
    flat = bytearray(end - base)

    for address, offset, filesz, _ in segments:
        start = address - base
        flat[start : start + filesz] = image[offset : offset + filesz]

    return flat


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kernel", required=True, help="the kernel ELF to wrap")
    parser.add_argument("--output", required=True, help="the flat image to write")
    parser.add_argument(
        "--ram-base",
        required=True,
        help="the physical address RAM starts at, which text_offset is measured from",
    )
    parser.add_argument(
        "--load-address",
        required=True,
        help="where the boot header goes, which is where the loader enters",
    )
    arguments = parser.parse_args()

    ram_base = int(arguments.ram_base, 0)
    header_address = int(arguments.load_address, 0)

    image = pathlib.Path(arguments.kernel).read_bytes()
    segments = load_segments(image)
    if not segments:
        sys.stderr.write("mkarm64image: the kernel has no loadable segments\n")
        return 1

    kernel_address = min(address for address, _, _, _ in segments)
    if kernel_address <= header_address:
        sys.stderr.write(
            f"mkarm64image: the kernel loads at {kernel_address:#x}, which is not above "
            f"the boot header at {header_address:#x}\n"
        )
        return 1

    padding = kernel_address - header_address
    flat = flatten(image, segments, kernel_address)

    # The entry is a physical address: the linker script derives it from _start
    # less the kernel mapping, because the loader enters with the MMU off.
    entry = read_u64(image, kEhdrEntry)
    distance = entry - header_address
    if distance % 4 or not (-(1 << 27) <= distance < (1 << 27)):
        sys.stderr.write(
            f"mkarm64image: the entry point at {entry:#x} is not reachable by a branch from {header_address:#x}\n"
        )
        return 1

    branch = 0x14000000 | ((distance // 4) & 0x03FFFFFF)
    nop = 0xD503201F

    header = struct.pack(
        "<IIQQQQQQII",
        branch,
        nop,
        header_address - ram_base,  # text_offset
        padding + len(flat),  # image_size, bss included
        0,  # flags: little-endian, and honour text_offset
        0,  # res2
        0,  # res3
        0,  # res4
        kArm64Magic,
        0,  # res5
    )

    assert len(header) == 64

    pathlib.Path(arguments.output).write_bytes(header + bytes(padding - len(header)) + bytes(flat))
    return 0


if __name__ == "__main__":
    sys.exit(main())
