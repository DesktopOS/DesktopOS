#!/usr/bin/env python3
"""Pack the boot archive -- the single path tree the kernel is handed at boot.

This replaces the list of separate boot loader modules that used to carry one file each.
One blob rather than N is what makes the same set of files deliverable on machines whose
firmware has no concept of multiple modules: the PC's EFI loader reads it off the boot volume,
ARM board gets it as a ramdisk pointed at by the device tree.
Only the delivery differs; common/boot_archive.cpp is the reader on both sides of the system.

Format (little-endian throughout; common/boot_archive.cpp mirrors it):

    Header, at offset 0                                       40 bytes
        char     magic[8]            "DTOPARCH"
        uint32   version             1
        uint32   headerSize          40 -- offset of the entry table
        uint32   entrySize           80 -- stride of the entry table
        uint32   entryCount
        uint32   payloadAlignment    power of two
        uint32   reserved            0
        uint64   archiveSize         total bytes, including trailing padding

    Entry, at headerSize + index * entrySize                  80 bytes
        char     path[64]            canonical absolute ASCII path, NUL-terminated
        uint64   offset              from the start of the archive
        uint64   size                payload bytes, excluding padding

headerSize and entrySize are stored rather than assumed so that a later version can append
fields to either structure without breaking a reader that steps by them.

Two guarantees the kernel relies on:

  * Every payload starts at a multiple of payloadAlignment (4096 by default), so an image
    can eventually be mapped in place rather than copied out of the archive.
  * All padding is zero, and every payload is followed by at least one zero byte -- note the
    `+ 1` in the layout loop below. That is what lets a text payload be handed to a parser as
    a C string without first copying it somewhere NUL-terminated.

Directories are implicit in the paths. The reader can enumerate the direct files in one without
storing directory records, and an empty directory therefore has no representation in this archive.

Entries are written in the order given on the command line. Nothing here depends on the clock or
the filesystem beyond file contents, so the output is reproducible.
"""

from __future__ import annotations

import argparse
import os
import struct
import sys

MAGIC = b"DTOPARCH"
VERSION = 2
HEADER_SIZE = 40
ENTRY_SIZE = 80
NAME_SIZE = 64

HEADER_FORMAT = "<8sIIIIIIQ"
ENTRY_FORMAT = f"<{NAME_SIZE}sQQ"


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def build(entries: list[tuple[str, bytes]], alignment: int) -> bytes:
    table_end = HEADER_SIZE + ENTRY_SIZE * len(entries)

    # The +1 is the guaranteed trailing zero byte: a payload that is an exact multiple of the
    # alignment still gets a full block of padding after it.
    offset = align_up(table_end, alignment)
    placed = []
    for _, data in entries:
        placed.append(offset)
        offset += align_up(len(data) + 1, alignment)

    archive = bytearray(offset)
    struct.pack_into(
        HEADER_FORMAT,
        archive,
        0,
        MAGIC,
        VERSION,
        HEADER_SIZE,
        ENTRY_SIZE,
        len(entries),
        alignment,
        0,
        offset,
    )

    for index, ((name, data), payload_offset) in enumerate(zip(entries, placed)):
        struct.pack_into(
            ENTRY_FORMAT,
            archive,
            HEADER_SIZE + index * ENTRY_SIZE,
            name.encode("ascii"),
            payload_offset,
            len(data),
        )
        archive[payload_offset : payload_offset + len(data)] = data

    return bytes(archive)


def path_error(path: str) -> str | None:
    if not path.isascii():
        return "path must be ASCII"

    if len(path.encode("ascii")) >= NAME_SIZE:
        return f"path is too long (limit {NAME_SIZE - 1:d})"

    if not path.startswith("/"):
        return "path must be absolute"

    if path == "/" or path.endswith("/"):
        return "path must name a file"

    components = path.split("/")[1:]
    if any(not component for component in components):
        return "path has an empty component"

    if any(component in (".", "..") for component in components):
        return 'path cannot contain "." or ".."'

    return None


def read_entries(pairs: list[list[str]]) -> list[tuple[str, bytes]]:
    entries = []
    seen = set()

    for archive_path, source_path in pairs:
        if error := path_error(archive_path):
            sys.stderr.write(f"mkbootarchive: {error}: {archive_path}\n")
            raise SystemExit(1)

        if archive_path in seen:
            sys.stderr.write(f"mkbootarchive: duplicate archive path: {archive_path}\n")
            raise SystemExit(1)
        seen.add(archive_path)

        if not os.path.isfile(source_path):
            sys.stderr.write(f"mkbootarchive: missing input: {source_path}\n")
            raise SystemExit(1)

        with open(source_path, "rb") as handle:
            entries.append((archive_path, handle.read()))

    return entries


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", required=True, help="archive to produce")
    parser.add_argument(
        "--entry",
        nargs=2,
        action="append",
        default=[],
        metavar=("ARCHIVE_PATH", "FILE"),
        help="a file to pack at an absolute archive path; repeat once per entry",
    )
    parser.add_argument(
        "--alignment",
        type=int,
        default=4096,
        help="payload alignment in bytes, a power of two (default: %(default)d)",
    )
    options = parser.parse_args()

    if options.alignment <= 0 or options.alignment & (options.alignment - 1):
        sys.stderr.write(f"mkbootarchive: alignment must be a power of two: {options.alignment:d}\n")
        return 1

    if not options.entry:
        sys.stderr.write("mkbootarchive: at least one --entry is required\n")
        return 1

    archive = build(read_entries(options.entry), options.alignment)

    directory = os.path.dirname(options.output)
    if directory:
        os.makedirs(directory, exist_ok=True)

    with open(options.output, "wb") as handle:
        handle.write(archive)

    return 0


if __name__ == "__main__":
    sys.exit(main())
