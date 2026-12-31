"""Partition tables: the master boot record, and the GUID partition table over it.

Shared by tools/mkfatimage.py, which writes a disk holding one FAT volume,
tools/mkdiskimage.py, which composes several already-built volumes onto one disk, and
tools/deploy.py, which reads a stick's table back before writing into it.
Identifiers are derived rather than random, so that rebuilding an image produces the
same disk -- firmware that recorded a boot entry for one would not recognise another."""

from __future__ import annotations

import binascii
import struct
import uuid

SECTOR_SIZE = 512

# The geometry MS-DOS assumed, which partitioning tools still write into CHS fields nothing has read in decades. Present
# only for consistency.
HEADS = 255
SECTORS_PER_TRACK = 63

PARTITION_TYPE_FAT32_LBA = 0x0C

# The MBR type marking an EFI system partition. UEFI firmware looks for it when booting an MBR-partitioned disk, and
# reads \EFI\BOOT\BOOTX64.EFI from it.
PARTITION_TYPE_ESP = 0xEF

# The type marking a disk as GPT-partitioned, so an MBR-only reader sees one partition covering the disk rather than
# free space to write into.
PARTITION_TYPE_PROTECTIVE = 0xEE

# The MBR type for a desktopfs partition. 0x7f is reserved for systems without an assigned type, which fits: nothing
# else reads it, and the partition layer does not match on it, since a volume identifies its contents in its first
# block, and a table byte that had to agree would be a second place to be wrong.
PARTITION_TYPE_DESKTOPFS = 0x7F

BOOTABLE = 0x80

# The GUID of an EFI system partition in a GPT, from the UEFI specification.
GPT_TYPE_ESP = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")

# The type used for non-ESP partitions: "Microsoft basic data", conventional for partitions whose contents identify
# themselves.
GPT_TYPE_DATA = uuid.UUID("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7")

# DesktopOS's own: a system slot, and any other desktopfs volume. See services/storage.md#partition-types, and
# common-include/desktop/partition_types.h, which must match.
GPT_TYPE_SYSTEM = uuid.UUID("5a9fa894-b111-413e-a052-d2592dcaf516")
GPT_TYPE_VOLUME = uuid.UUID("c7310633-82f0-489a-88a6-26c6c7c11655")

# Three of Apple's: what an Apple silicon Mac starts from, an APFS container, and what it recovers with. The system
# changes none, nor the table of a disk that has one; see services/storage.md#a-macs-disk.
GPT_TYPE_APPLE_BOOT = uuid.UUID("69646961-6700-11aa-aa11-00306543ecac")
GPT_TYPE_APPLE_APFS = uuid.UUID("7c3457ef-0000-11aa-aa11-00306543ecac")
GPT_TYPE_APPLE_RECOVERY = uuid.UUID("52637672-7900-11aa-aa11-00306543ecac")
GPT_TYPE_APPLE_BOOTER = uuid.UUID("426f6f74-0000-11aa-aa11-00306543ecac")

# The unique GUID of a partition that takes the rest of its disk the first time the system finds it, as a disk image's
# data volume does when written to a larger disk; the system gives it a random one as it does. See
# services/storage.md#a-first-boot, and kFirstBootGuid in services/volumes/guidtable.h, which must match.
GPT_FIRST_BOOT = uuid.UUID("7b1b55ce-913a-474c-b991-946c57f7f26e")

# The namespace for deriving disk and partition GUIDs. They must be stable across builds, since a rebuilt image with new
# GUIDs is a different disk to firmware that recorded a boot entry for it, so they derive from the volume serial.
GPT_NAMESPACE = uuid.UUID("6ba7b812-9dad-11d1-80b4-00c04fd430c8")

# A GPT header occupies 92 bytes of a sector, and the entry array after it is 128 entries of 128 bytes: 32 sectors,
# which with the header and the protective MBR makes 34 sectors at the start and 33 at the end.
GPT_HEADER_SIZE = 92
GPT_ENTRY_SIZE = 128
GPT_ENTRY_COUNT = 128
GPT_ENTRY_SECTORS = GPT_ENTRY_COUNT * GPT_ENTRY_SIZE // SECTOR_SIZE
GPT_RESERVED_SECTORS = 1 + GPT_ENTRY_SECTORS
GPT_REVISION = 0x00010000
GPT_SIGNATURE = b"EFI PART"


class Partition:
    """One partition to place: its start, length and name.

    `kind` is a GUID for GPT or a type byte for MBR; a caller writing both supplies both. `serial` distinguishes this
    partition from others on the disk when deriving its identifier, so it must be unique among them. `unique`, when
    given, is the identifier instead, such as GPT_FIRST_BOOT.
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
        unique: uuid.UUID | None = None,
    ) -> None:
        self.first_lba = first_lba
        self.sectors = sectors
        self.kind = kind
        self.label = label
        self.serial = serial
        self.bootable = bootable
        self.mbr_kind = mbr_kind
        self.unique = unique


def chs(lba: int) -> bytes:
    """The three-byte cylinder/head/sector encoding of an LBA, saturated as the specification requires."""
    cylinder, remainder = divmod(lba, HEADS * SECTORS_PER_TRACK)
    head, index = divmod(remainder, SECTORS_PER_TRACK)

    if cylinder > 1023:
        return bytes([0xFE, 0xFF, 0xFF])

    return bytes([head, ((cylinder >> 2) & 0xC0) | (index + 1), cylinder & 0xFF])


def partition_entry(first_lba: int, sectors: int, kind: int, bootable: bool) -> bytes:
    """One 16-byte table slot."""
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

    A slot with no type is unused, so unused slots past the last partition are left zeroed rather than describing
    zero-block partitions.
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
    """A GUID identical across builds and distinct for each purpose."""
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

    The header's checksum covers only the header, with that field zeroed, so it is computed last over a copy exactly
    `GPT_HEADER_SIZE` long; a reader hashing the whole sector, or including the field, gets a different value and
    rejects the disk.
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
    """The whole GPT as (LBA, bytes) pairs to write: the protective MBR, both headers and both arrays.

    `serial` identifies the disk, and each partition's identifier is derived from its own. The array always has
    GPT_ENTRY_COUNT slots regardless of contents, since the header checksum and the backup's position cover all of it.
    """
    array = b"".join(
        gpt_entry(
            entry.kind,
            entry.unique or stable_guid("partition", entry.serial),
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

    # A protective MBR describes one partition spanning the disk, saturated at the four-byte maximum.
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


def read_partitions(table: bytes) -> list[tuple[str, int, int]] | None:
    """The partitions a GPT lists, as (name, first byte, length in bytes), from a disk with 512-byte sectors.

    `table` is the protective MBR, the primary header and its array: GPT_RESERVED_SECTORS + 1 sectors. None when they
    are not a valid GPT, so a disk partitioned by something else is never mistaken for one of ours.
    """
    header = table[SECTOR_SIZE : SECTOR_SIZE + GPT_HEADER_SIZE]
    if len(header) < GPT_HEADER_SIZE or header[:8] != GPT_SIGNATURE:
        return None
    if binascii.crc32(header[:16] + bytes(4) + header[20:]) != int.from_bytes(header[16:20], "little"):
        return None

    entry_lba, count, size, crc = struct.unpack_from("<QIII", header, 72)
    array = table[entry_lba * SECTOR_SIZE : entry_lba * SECTOR_SIZE + count * size]
    if size < GPT_ENTRY_SIZE or len(array) < count * size or binascii.crc32(array) != crc:
        return None

    found = []
    for at in range(0, count * size, size):
        kind = array[at : at + 16]
        if not any(kind):
            continue
        first, last = struct.unpack_from("<QQ", array, at + 32)
        name = array[at + 56 : at + 128].decode("utf-16-le").split("\0")[0]
        found.append((name, first * SECTOR_SIZE, (last - first + 1) * SECTOR_SIZE))
    return found
