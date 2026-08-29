#!/usr/bin/env python3
"""Build the volume image -- a partitioned disk with a FAT32 filesystem the system mounts.

This is the disk the OS reads files off, as opposed to tools/mkdisk.py's pattern image, which
exists to check that a block driver reads the sector it was asked for. Its filesystem root is the
system install mounted at /Desktop; the boot archive carries the subset needed to reach it.

The layout is a master boot record and one partition:

    LBA 0            the MBR written below: one entry, type 0x0c, bootable
    LBA 1..2047      unused, and where a boot loader's own code would go
    LBA 2048..       the FAT32 volume

MBR rather than GPT because the two firmwares this has to survive contact with want it: the
Raspberry Pi 4 reads a FAT partition out of an MBR, and GRUB's BIOS path is simplest with one.
The partition starts a megabyte in for the same reason every partitioning tool has done so since
about 2009 -- it is aligned to any erase block a device is likely to have, and it leaves room in
front for a boot loader.

FAT32 because it is the one format both of those firmwares read, so the system has to be able to
read it eventually whatever else it also learns.

**The size has a floor, and it is not a soft one.** FAT32 is defined as a volume of at least 65525
clusters; below that the same bytes are a FAT16 volume and a strict reader is right to reject what
this produces. At 512-byte sectors and one sector per cluster the floor is about 33 MB, so the
default here is 64 MB. Shrinking it to save a build artifact some megabytes is how a volume that
mounts on the host stops mounting here.

The partition table is written here and the filesystem interior is left to mtools. That split is
deliberate: the MBR is forty lines of struct packing that can be read and tested, and mpartition's
CHS geometry handling is the part of mtools worth not depending on -- while the FAT interior is
exactly the kind of thing not worth hand-writing when a host tool already gets it right.

Output is reproducible: the volume serial number is fixed, and file timestamps come from
SOURCE_DATE_EPOCH rather than from the build outputs being copied in.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

# The fixture files below are the same self-describing sectors the pattern disk is made of, so the
# test that reads one through the filesystem checks it the same way the block test already does.
from mkdisk import SECTOR, sector

SECTOR_SIZE = SECTOR
DEFAULT_SIZE = 64 * 1024 * 1024
DEFAULT_PARTITION_OFFSET = 1024 * 1024

# "DTOP", which mtools renders as the volume serial 4454-4F50.
VOLUME_SERIAL = "44544f50"

# 2000-01-01 UTC. Any fixed instant would do -- the point is that it is fixed, so that copying a
# rebuilt binary in does not change these bytes. Not 1980-01-01, which is the earliest a FAT
# directory entry can express and so lands before the epoch in any timezone west of Greenwich,
# where mtools wraps it round to 2107.
FIXED_TIMESTAMP = 946684800

# The geometry MS-DOS assumed and every partitioning tool still writes into a CHS field nothing has
# read this century. It is here so the field is consistent rather than because it means anything.
HEADS = 255
SECTORS_PER_TRACK = 63

PARTITION_TYPE_FAT32_LBA = 0x0C

# What a desktopfs partition is marked with. 0x7f is the type set aside for a system that has not
# been given one of its own, which is exactly what this is: nothing else reads it, and the partition
# layer does not match on it -- a volume says what it holds in its first block, and a byte in a
# table that had to agree with that would be a second place for the answer to be wrong.
PARTITION_TYPE_DESKTOPFS = 0x7F

BOOTABLE = 0x80


def chs(lba: int) -> bytes:
    """The three-byte cylinder/head/sector encoding of an LBA, saturated the way the spec asks."""
    cylinder, remainder = divmod(lba, HEADS * SECTORS_PER_TRACK)
    head, index = divmod(remainder, SECTORS_PER_TRACK)

    if cylinder > 1023:
        return bytes([0xFE, 0xFF, 0xFF])

    return bytes([head, ((cylinder >> 2) & 0xC0) | (index + 1), cylinder & 0xFF])


def partition_entry(first_lba: int, sectors: int, kind: int, bootable: bool) -> bytes:
    """One sixteen-byte slot of the table."""
    entry = bytearray(16)
    entry[0] = BOOTABLE if bootable else 0
    entry[1:4] = chs(first_lba)
    entry[4] = kind
    entry[5:8] = chs(first_lba + sectors - 1)
    entry[8:12] = first_lba.to_bytes(4, "little")
    entry[12:16] = sectors.to_bytes(4, "little")
    return bytes(entry)


def master_boot_record(
    first_lba: int,
    sectors: int,
    kind: int = PARTITION_TYPE_FAT32_LBA,
    bootable: bool = True,
) -> bytes:
    """The 512 bytes at LBA 0: no boot code, one partition, the signature."""
    return partitions([(first_lba, sectors, kind, bootable)])


def partitions(entries: list[tuple[int, int, int, bool]]) -> bytes:
    """The 512 bytes at LBA 0 for up to four partitions.

    A slot of no type is unused, which is how a table with one partition in it says that the other
    three are not partitions of zero blocks -- so the slots past the end are simply left zeroed.
    """
    if len(entries) > 4:
        raise ValueError("a master boot record holds four partitions")

    record = bytearray(SECTOR_SIZE)
    for index, (first_lba, sectors, kind, bootable) in enumerate(entries):
        at = 446 + index * 16
        record[at : at + 16] = partition_entry(first_lba, sectors, kind, bootable)

    record[510:512] = b"\x55\xaa"
    return bytes(record)


def path_error(path: str) -> str | None:
    if not path.isascii():
        return "path must be ASCII"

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


def serial_error(serial: str) -> str | None:
    if len(serial) != 8 or any(character not in "0123456789abcdefABCDEF" for character in serial):
        return "the volume serial must be exactly eight hexadecimal digits"
    return None


def fixture(sectors: int) -> bytes:
    return b"".join(sector(number) for number in range(sectors))


class Volume:
    """The mtools side: format the partition, then make directories and copy files into it."""

    def __init__(self, image: str, offset: int, label: str, serial: str, hidden: int | None = None) -> None:
        self.drive = f"{image}@@{offset:d}" if offset else image
        self.image = image
        self.offset = offset

        # What the BIOS parameter block records as the sectors in front of this volume. It is where
        # the volume sits on the disk it will be part of, which is not where it sits in the file
        # being written: a bare volume is written at nothing and mounted at a megabyte in.
        self.hidden = offset if hidden is None else hidden
        self.label = label
        self.serial = serial
        self.made = {"/"}
        self.environment = dict(os.environ)
        # mtools otherwise complains that the sector count is not a whole number of tracks, which is
        # true of every image whose size is a round number of bytes.
        self.environment["MTOOLS_SKIP_CHECK"] = "1"
        self.environment.setdefault("SOURCE_DATE_EPOCH", str(FIXED_TIMESTAMP))

    def run(self, program: str, *arguments: str, stdin: bytes | None = None) -> None:
        command = [program, "-i", self.drive, *arguments]
        result = subprocess.run(command, env=self.environment, input=stdin, capture_output=True)
        if result.returncode != 0:
            sys.stderr.write(f"mkfatimage: {' '.join(command)} failed:\n")
            sys.stderr.write(result.stderr.decode(errors="replace"))
            raise SystemExit(1)

    def format(self, sectors: int) -> None:
        # -c 1 is one sector per cluster, which is the most clusters a volume this size can hold, and
        # -H is the hidden sector count: where in the disk this volume starts, which the BPB records.
        settings = {
            "-c": "1",
            "-T": str(sectors),
            "-h": str(HEADS),
            "-s": str(SECTORS_PER_TRACK),
            "-H": str(self.hidden // SECTOR_SIZE),
            "-N": self.serial,
            "-v": self.label,
        }
        flags = [value for setting in settings.items() for value in setting]

        # -F asks for FAT32 rather than letting the volume size choose the width.
        self.run("mformat", "-F", *flags, "::")

    def directory(self, path: str) -> None:
        """Make `path` and every parent of it, once each."""
        if path in self.made:
            return
        self.directory(os.path.dirname(path) or "/")
        self.run("mmd", f"::{path}")
        self.made.add(path)

    def write(self, path: str, data: bytes) -> None:
        self.directory(os.path.dirname(path) or "/")
        self.run("mcopy", "-o", "-", f"::{path}", stdin=data)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", required=True, help="image to produce")
    parser.add_argument(
        "--size",
        type=int,
        default=DEFAULT_SIZE,
        help="image size in bytes (default: %(default)d, and see the note on the FAT32 floor)",
    )
    parser.add_argument(
        "--partition-offset",
        type=int,
        default=DEFAULT_PARTITION_OFFSET,
        help="where the partition begins, in bytes (default: %(default)d)",
    )
    parser.add_argument(
        "--bare",
        action="store_true",
        help="write the volume alone, with no master boot record in front of it, for embedding in a"
        " disk somebody else assembles; --partition-offset is then where it will sit on that disk",
    )
    parser.add_argument("--label", default="DESKTOPOS", help="volume label (default: %(default)s)")
    parser.add_argument(
        "--serial",
        default=VOLUME_SERIAL,
        help="eight hexadecimal digits for the FAT volume serial (default: %(default)s)",
    )
    parser.add_argument(
        "--entry",
        nargs=2,
        action="append",
        default=[],
        metavar=("IMAGE_PATH", "FILE"),
        help="a file to place at an absolute path in the volume; repeat once per entry",
    )
    parser.add_argument(
        "--fixture",
        nargs=2,
        action="append",
        default=[],
        metavar=("IMAGE_PATH", "SECTORS"),
        help="a generated file of that many self-describing 512-byte sectors; see tools/mkdisk.py",
    )
    options = parser.parse_args()

    if error := serial_error(options.serial):
        sys.stderr.write(f"mkfatimage: {error}\n")
        return 1
    options.serial = options.serial.lower()

    if options.partition_offset % SECTOR_SIZE or options.partition_offset < SECTOR_SIZE:
        sys.stderr.write("mkfatimage: the partition must begin at a whole sector past the MBR\n")
        return 1

    if options.size % SECTOR_SIZE or options.size <= options.partition_offset:
        sys.stderr.write("mkfatimage: the image must be a whole number of sectors, and hold a partition\n")
        return 1

    first_lba = options.partition_offset // SECTOR_SIZE
    sectors = options.size // SECTOR_SIZE if options.bare else (options.size - options.partition_offset) // SECTOR_SIZE

    contents: list[tuple[str, bytes]] = []
    seen: set[str] = set()

    for image_path, source in options.entry:
        if not os.path.isfile(source):
            sys.stderr.write(f"mkfatimage: missing input: {source}\n")
            return 1
        with open(source, "rb") as handle:
            contents.append((image_path, handle.read()))

    for image_path, count in options.fixture:
        contents.append((image_path, fixture(int(count, 0))))

    for image_path, _ in contents:
        if error := path_error(image_path):
            sys.stderr.write(f"mkfatimage: {error}: {image_path}\n")
            return 1
        if image_path in seen:
            sys.stderr.write(f"mkfatimage: duplicate image path: {image_path}\n")
            return 1
        seen.add(image_path)

    directory = os.path.dirname(options.output)
    if directory:
        os.makedirs(directory, exist_ok=True)

    with open(options.output, "wb") as handle:
        handle.truncate(0)
        if not options.bare:
            handle.write(master_boot_record(first_lba, sectors))
        handle.truncate(options.size)

    volume = Volume(
        options.output,
        0 if options.bare else options.partition_offset,
        options.label,
        options.serial,
        hidden=options.partition_offset,
    )
    volume.format(sectors)
    for image_path, data in contents:
        volume.write(image_path, data)

    return 0


if __name__ == "__main__":
    sys.exit(main())
