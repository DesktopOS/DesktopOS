#!/usr/bin/env python3
"""Build a disk with one FAT32 partition using mtools, partitioned MBR or GPT.
The partition starts at LBA 2048; a GPT reserves the last 33 sectors for its
backup. FAT32 requires at least 65525 clusters; the default image is 64 MiB.
Use a fixed volume serial and SOURCE_DATE_EPOCH timestamps for reproducibility."""

from __future__ import annotations

import argparse
import binascii
import os
import struct
import subprocess
import sys
import uuid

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

# What an EFI system partition is marked with in a master boot record. UEFI firmware looks for this
# type when it boots a disk partitioned that way, and reads \EFI\BOOT\BOOTX64.EFI off it.
PARTITION_TYPE_ESP = 0xEF

# And what marks the whole disk as GPT-partitioned, so that a reader which only understands a master
# boot record sees one partition covering everything rather than free space it might write into.
PARTITION_TYPE_PROTECTIVE = 0xEE

# The GUID an EFI system partition carries in a GPT, from the UEFI specification.
GPT_TYPE_ESP = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")

# What this writer puts on a partition that is not an ESP: "Microsoft basic data", which is what
# everything uses for a partition whose contents speak for themselves.
GPT_TYPE_DATA = uuid.UUID("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7")

# The namespace the disk and partition GUIDs are derived in. They have to be stable across builds --
# a rebuilt image whose GUIDs moved is a different disk to any firmware that recorded a boot entry
# for it -- so they are a function of the volume serial rather than random.
GPT_NAMESPACE = uuid.UUID("6ba7b812-9dad-11d1-80b4-00c04fd430c8")

# A GPT header is 92 bytes of a sector, and the array behind it is 128 entries of 128 bytes: 32
# sectors, which with the header and the protective record is the 34 in front and the 33 behind.
GPT_HEADER_SIZE = 92
GPT_ENTRY_SIZE = 128
GPT_ENTRY_COUNT = 128
GPT_ENTRY_SECTORS = GPT_ENTRY_COUNT * GPT_ENTRY_SIZE // SECTOR_SIZE
GPT_RESERVED_SECTORS = 1 + GPT_ENTRY_SECTORS
GPT_REVISION = 0x00010000
GPT_SIGNATURE = b"EFI PART"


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


def stable_guid(purpose: str, serial: str) -> uuid.UUID:
    """A GUID that is the same every time this image is built, and different for each purpose."""
    return uuid.uuid5(GPT_NAMESPACE, f"{purpose}:{serial}")


def gpt_entry(kind: uuid.UUID, unique: uuid.UUID, first_lba: int, last_lba: int, name: str) -> bytes:
    """One 128-byte slot of the partition array. The name is UTF-16, padded to 36 characters."""
    encoded = name.encode("utf-16-le")[: 36 * 2]
    return (
        kind.bytes_le
        + unique.bytes_le
        + struct.pack("<QQQ", first_lba, last_lba, 0)
        + encoded
        + bytes(72 - len(encoded))
    )


def gpt_header(
    my_lba: int,
    alternate_lba: int,
    entry_lba: int,
    first_usable: int,
    last_usable: int,
    disk_guid: uuid.UUID,
    entries: bytes,
) -> bytes:
    """The 92-byte header, with both checksums filled in.

    The header's own checksum covers the header alone with that field zeroed, which is why it is
    computed last and over a copy that is exactly `GPT_HEADER_SIZE` long -- a reader that hashes the
    whole sector, or that leaves the field in, gets a different answer and rejects the disk.
    """
    header = bytearray(
        GPT_SIGNATURE
        + struct.pack(
            "<IIII QQQQ",
            GPT_REVISION,
            GPT_HEADER_SIZE,
            0,
            0,
            my_lba,
            alternate_lba,
            first_usable,
            last_usable,
        )
        + disk_guid.bytes_le
        + struct.pack("<QIII", entry_lba, GPT_ENTRY_COUNT, GPT_ENTRY_SIZE, binascii.crc32(entries))
    )

    assert len(header) == GPT_HEADER_SIZE
    header[16:20] = binascii.crc32(bytes(header)).to_bytes(4, "little")
    return bytes(header)


def guid_partition_table(
    disk_sectors: int,
    first_lba: int,
    sectors: int,
    kind: uuid.UUID,
    label: str,
    serial: str,
) -> list[tuple[int, bytes]]:
    """The whole of a GPT as (LBA, bytes) to write: protective record, both headers, both arrays."""
    entries = gpt_entry(
        kind,
        stable_guid("partition", serial),
        first_lba,
        first_lba + sectors - 1,
        label,
    ) + bytes((GPT_ENTRY_COUNT - 1) * GPT_ENTRY_SIZE)

    first_usable = 1 + GPT_RESERVED_SECTORS
    last_usable = disk_sectors - 1 - GPT_RESERVED_SECTORS
    backup_entry_lba = last_usable + 1
    disk_guid = stable_guid("disk", serial)

    # A protective record names one partition of the whole disk, saturated at what four bytes hold.
    protective = partitions([(1, min(disk_sectors - 1, 0xFFFFFFFF), PARTITION_TYPE_PROTECTIVE, False)])

    return [
        (0, protective),
        (
            1,
            gpt_header(1, disk_sectors - 1, 2, first_usable, last_usable, disk_guid, entries),
        ),
        (2, entries),
        (backup_entry_lba, entries),
        (
            disk_sectors - 1,
            gpt_header(disk_sectors - 1, 1, backup_entry_lba, first_usable, last_usable, disk_guid, entries),
        ),
    ]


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
            "-H": str(self.offset // SECTOR_SIZE),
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
        help="how the disk is partitioned (default: %(default)s). A UEFI machine wants gpt; the"
        " Raspberry Pi's firmware reads nothing but mbr",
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

    # A GPT keeps its backup in the last sectors of the disk, so the partition stops short of them.
    # An MBR has nothing behind the partition and it runs to the end.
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
            first_lba,
            sectors,
            GPT_TYPE_ESP if options.esp else GPT_TYPE_DATA,
            options.label,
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
