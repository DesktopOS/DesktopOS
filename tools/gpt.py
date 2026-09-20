#!/usr/bin/env python3
"""Partition tables: the master boot record, and the GUID partition table over it.

Shared by tools/mkfatimage.py, which writes a disk holding one FAT volume, and
tools/mkdiskimage.py, which composes several already-built volumes onto one disk.
Identifiers are derived rather than random, so that rebuilding an image produces the
same disk -- firmware that recorded a boot entry for one would not recognise another."""

from __future__ import annotations

import binascii
import struct
import uuid

SECTOR_SIZE = 512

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

# What a desktopfs partition is marked with. 0x7f is the type set aside for a system that has not
# been given one of its own, which is exactly what this is: nothing else reads it, and the partition
# layer does not match on it -- a volume says what it holds in its first block, and a byte in a
# table that had to agree with that would be a second place for the answer to be wrong.
PARTITION_TYPE_DESKTOPFS = 0x7F

BOOTABLE = 0x80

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


class Partition:
    """One partition to place: where it starts, how long it is, and what it is called.

    `kind` is a GUID for a GPT and a type byte for a master boot record; a caller writing both
    supplies both. `serial` distinguishes this partition from the others on the same disk when its
    identifier is derived, so it has to differ between them.
    """

    def __init__(
        self,
        first_lba: int,
        sectors: int,
        kind: uuid.UUID,
        label: str,
        serial: str,
        bootable: bool = False,
        mbr_kind: int = PARTITION_TYPE_FAT32_LBA,
    ) -> None:
        self.first_lba = first_lba
        self.sectors = sectors
        self.kind = kind
        self.label = label
        self.serial = serial
        self.bootable = bootable
        self.mbr_kind = mbr_kind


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


def master_boot_record(
    first_lba: int,
    sectors: int,
    kind: int = PARTITION_TYPE_FAT32_LBA,
    bootable: bool = True,
) -> bytes:
    """The 512 bytes at LBA 0: no boot code, one partition, the signature."""
    return partitions([(first_lba, sectors, kind, bootable)])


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


def guid_partition_table(disk_sectors: int, entries: list[Partition], serial: str) -> list[tuple[int, bytes]]:
    """The whole of a GPT as (LBA, bytes) to write: protective record, both headers, both arrays.

    `serial` identifies the disk itself, and each partition's own identifier is derived from its
    own. The array is always GPT_ENTRY_COUNT slots whatever is in it, because both the header's
    checksum and the backup's position are computed over the whole of it.
    """
    array = b"".join(
        gpt_entry(
            entry.kind,
            stable_guid("partition", entry.serial),
            entry.first_lba,
            entry.first_lba + entry.sectors - 1,
            entry.label,
        )
        for entry in entries
    )
    if len(entries) > GPT_ENTRY_COUNT:
        raise ValueError(f"a GUID partition table holds {GPT_ENTRY_COUNT} partitions")
    array += bytes((GPT_ENTRY_COUNT - len(entries)) * GPT_ENTRY_SIZE)

    first_usable = 1 + GPT_RESERVED_SECTORS
    last_usable = disk_sectors - 1 - GPT_RESERVED_SECTORS
    backup_entry_lba = last_usable + 1
    disk_guid = stable_guid("disk", serial)

    for entry in entries:
        if entry.first_lba < first_usable or entry.first_lba + entry.sectors - 1 > last_usable:
            raise ValueError(f"partition {entry.label} does not fit between the two partition tables")

    # A protective record names one partition of the whole disk, saturated at what four bytes hold.
    protective = partitions([(1, min(disk_sectors - 1, 0xFFFFFFFF), PARTITION_TYPE_PROTECTIVE, False)])

    return [
        (0, protective),
        (1, gpt_header(1, disk_sectors - 1, 2, first_usable, last_usable, disk_guid, array)),
        (2, array),
        (backup_entry_lba, array),
        (
            disk_sectors - 1,
            gpt_header(disk_sectors - 1, 1, backup_entry_lba, first_usable, last_usable, disk_guid, array),
        ),
    ]
