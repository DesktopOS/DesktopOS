#!/usr/bin/env python3
"""Build a disk with one FAT32 partition using mtools, partitioned MBR or GPT.
The partition starts at LBA 2048; a GPT reserves the last 33 sectors for its
backup. FAT32 requires at least 65525 clusters; the default image is 64 MB.
Use a fixed volume serial and SOURCE_DATE_EPOCH timestamps for reproducibility."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

# Fixture files are built from self-describing sectors, so that a test reading one through the
# filesystem catches a wrong or misaligned block rather than only a short read.
from gpt import (
    GPT_RESERVED_SECTORS,
    GPT_TYPE_DATA,
    GPT_TYPE_ESP,
    HEADS,
    PARTITION_TYPE_ESP,
    PARTITION_TYPE_FAT32_LBA,
    SECTORS_PER_TRACK,
    Partition,
    guid_partition_table,
    master_boot_record,
)
from mkdisk import SECTOR, sector

SECTOR_SIZE = SECTOR
DEFAULT_SIZE = 64 * 1024 * 1024
DEFAULT_PARTITION_OFFSET = 1024 * 1024

# "DTOP", which mtools renders as the volume serial 4454-4F50.
VOLUME_SERIAL = "44544f50"

# 2000-01-01 UTC. Any fixed instant works; it only needs to be fixed so copying in a rebuilt binary does not change
# these bytes. Not 1980-01-01, the earliest a FAT directory entry can express, which falls before the epoch in time
# zones west of Greenwich, where mtools wraps it to 2107.
FIXED_TIMESTAMP = 946684800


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

    def __init__(self, image: str, offset: int, label: str, serial: str) -> None:
        self.drive = f"{image}@@{offset:d}"
        self.image = image
        self.offset = offset
        self.label = label
        self.serial = serial
        self.made = {"/"}
        self.environment = dict(os.environ)
        # mtools otherwise complains that the sector count is not a whole number of tracks, which is true of every image
        # with a round byte size.
        self.environment["MTOOLS_SKIP_CHECK"] = "1"
        self.environment.setdefault("SOURCE_DATE_EPOCH", str(FIXED_TIMESTAMP))

    def run(self, program: str, *arguments: str, stdin: bytes | None = None) -> None:
        command = [program, "-i", self.drive, *arguments]
        result = subprocess.run(command, env=self.environment, input=stdin, capture_output=True)
        if result.returncode != 0:
            sys.stderr.write(f"mkfatimage: {' '.join(command)} failed:\n")
            sys.stderr.write(result.stderr.decode(errors="replace"))
            raise SystemExit(1)

    def format(self, sectors: int, sector: int = SECTOR_SIZE) -> None:
        """Formats `sectors` sectors, of `sector` bytes: 512, or 4096 for a disk whose blocks are."""
        # -c 1 is one sector per cluster, the most clusters a volume this size can hold, and -H is the hidden sector
        # count: the volume's starting offset on the disk, recorded in the BPB. -S is the sector's size, as how often
        # 128 is doubled.
        settings = {
            "-c": "1",
            "-T": str(sectors),
            "-h": str(HEADS),
            "-s": str(SECTORS_PER_TRACK),
            "-H": str(self.offset // sector),
            "-S": str((sector // 128).bit_length() - 1),
            "-M": str(sector),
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
        "--scheme",
        choices=("mbr", "gpt"),
        default="mbr",
        help="how the disk is partitioned (default: %(default)s). A UEFI machine boots from gpt",
    )
    parser.add_argument(
        "--partition-type",
        type=lambda value: int(value, 0),
        default=PARTITION_TYPE_FAT32_LBA,
        help=f"the partition's MBR type byte, for --scheme mbr (default:"
        f" 0x{PARTITION_TYPE_FAT32_LBA:02x}; 0x{PARTITION_TYPE_ESP:02x} marks an EFI system"
        f" partition)",
    )
    parser.add_argument(
        "--esp",
        action="store_true",
        help="mark the partition as an EFI system partition, in whichever scheme is in use",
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

    if options.esp:
        options.partition_type = PARTITION_TYPE_ESP

    disk_sectors = options.size // SECTOR_SIZE
    first_lba = options.partition_offset // SECTOR_SIZE

    # A GPT keeps its backup in the disk's last sectors, so the partition stops short of them; with an MBR it runs to
    # the end.
    reserved = GPT_RESERVED_SECTORS if options.scheme == "gpt" else 0
    sectors = disk_sectors - reserved - first_lba
    if sectors <= 0:
        sys.stderr.write("mkfatimage: the image is too small to hold a partition and its table\n")
        return 1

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

    if options.scheme == "gpt":
        table = guid_partition_table(
            disk_sectors,
            [
                Partition(
                    first_lba,
                    sectors,
                    GPT_TYPE_ESP if options.esp else GPT_TYPE_DATA,
                    options.label,
                    options.serial,
                )
            ],
            options.serial,
        )
    else:
        table = [(0, master_boot_record(first_lba, sectors, options.partition_type))]

    with open(options.output, "wb") as handle:
        handle.truncate(0)
        handle.truncate(options.size)
        for lba, data in table:
            handle.seek(lba * SECTOR_SIZE)
            handle.write(data)

    volume = Volume(options.output, options.partition_offset, options.label, options.serial)
    volume.format(sectors)
    for image_path, data in contents:
        volume.write(image_path, data)

    return 0


if __name__ == "__main__":
    sys.exit(main())
