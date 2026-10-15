#!/usr/bin/env python3
"""Test the partition tables: the master boot record, and the GUID partition table over it."""

from __future__ import annotations

import binascii
import importlib.util
import struct
import unittest
import uuid
from pathlib import Path


def load_gpt():
    path = Path(__file__).with_name("gpt.py")
    spec = importlib.util.spec_from_file_location("gpt", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


gpt = load_gpt()

# The boot disk's, which is what these tables are modelled on.
VOLUME_SERIAL = "44544f50"


class MasterBootRecordTest(unittest.TestCase):
    def test_one_bootable_fat32_partition(self) -> None:
        record = gpt.master_boot_record(2048, 129024)

        self.assertEqual(len(record), gpt.SECTOR_SIZE)
        self.assertEqual(record[510:512], b"\x55\xaa")

        status, type_ = record[446], record[450]
        first, sectors = struct.unpack("<II", record[454:462])
        self.assertEqual(status, gpt.BOOTABLE)
        self.assertEqual(type_, gpt.PARTITION_TYPE_FAT32_LBA)
        self.assertEqual(first, 2048)
        self.assertEqual(sectors, 129024)

    def test_only_the_first_entry_is_used(self) -> None:
        record = gpt.master_boot_record(2048, 129024)

        self.assertEqual(record[0:446], bytes(446))
        self.assertEqual(record[462:510], bytes(48))

    def test_chs_saturates_past_what_it_can_express(self) -> None:
        # 2048 is head 32, sector 33 of cylinder 0, with the sector field one-based.
        self.assertEqual(gpt.chs(2048), bytes([32, 33, 0]))

        # Past 1023 cylinders the field cannot say where it is, and the convention is to say so
        # rather than to wrap.
        beyond = gpt.HEADS * gpt.SECTORS_PER_TRACK * 1024
        self.assertEqual(gpt.chs(beyond), b"\xfe\xff\xff")


class GuidPartitionTableTest(unittest.TestCase):
    # A 64 MB disk with the partition at the usual megabyte, which is what the boot disk is.
    SECTORS = 131072
    FIRST = 2048

    def table(self) -> dict[int, bytes]:
        sectors = self.SECTORS - gpt.GPT_RESERVED_SECTORS - self.FIRST
        return dict(
            gpt.guid_partition_table(
                self.SECTORS,
                [gpt.Partition(self.FIRST, sectors, gpt.GPT_TYPE_ESP, "BOOT", VOLUME_SERIAL)],
                VOLUME_SERIAL,
            )
        )

    def header_checksum_holds(self, header: bytes) -> bool:
        """The checksum covers the header alone, with its own field zeroed."""
        stated = int.from_bytes(header[16:20], "little")
        return binascii.crc32(header[:16] + bytes(4) + header[20 : gpt.GPT_HEADER_SIZE]) == stated

    def test_protective_record_covers_the_whole_disk(self) -> None:
        record = self.table()[0]

        self.assertEqual(record[510:512], b"\x55\xaa")
        self.assertEqual(record[450], gpt.PARTITION_TYPE_PROTECTIVE)

        first, sectors = struct.unpack("<II", record[454:462])
        self.assertEqual(first, 1)
        self.assertEqual(sectors, self.SECTORS - 1)

        # Not bootable: nothing reads a protective record to start a machine.
        self.assertEqual(record[446], 0)

    def test_header_describes_itself_and_its_backup(self) -> None:
        table = self.table()
        header = table[1]

        self.assertEqual(header[:8], gpt.GPT_SIGNATURE)
        self.assertEqual(len(header), gpt.GPT_HEADER_SIZE)
        self.assertTrue(self.header_checksum_holds(header))

        my, alternate, first_usable, last_usable = struct.unpack("<QQQQ", header[24:56])
        self.assertEqual(my, 1)
        self.assertEqual(alternate, self.SECTORS - 1)
        self.assertEqual(first_usable, 34)
        self.assertEqual(last_usable, self.SECTORS - 1 - gpt.GPT_RESERVED_SECTORS)

        entry_lba, count, size, checksum = struct.unpack("<QIII", header[72:92])
        self.assertEqual(entry_lba, 2)
        self.assertEqual(count, gpt.GPT_ENTRY_COUNT)
        self.assertEqual(size, gpt.GPT_ENTRY_SIZE)
        self.assertEqual(checksum, binascii.crc32(table[2]))

    def test_backup_header_mirrors_the_primary(self) -> None:
        table = self.table()
        primary, backup = table[1], table[self.SECTORS - 1]

        self.assertTrue(self.header_checksum_holds(backup))

        my, alternate = struct.unpack("<QQ", backup[24:40])
        self.assertEqual(my, self.SECTORS - 1)
        self.assertEqual(alternate, 1)

        # Everything but its own checksum, the two addresses and where its copy of the array is.
        self.assertEqual(primary[:16], backup[:16])
        self.assertEqual(primary[20:24], backup[20:24])
        self.assertEqual(primary[40:72], backup[40:72])
        self.assertEqual(struct.unpack("<Q", backup[72:80])[0], self.SECTORS - 1 - gpt.GPT_RESERVED_SECTORS + 1)
        self.assertEqual(primary[80:92], backup[80:92])

    def test_both_copies_of_the_array_are_the_same(self) -> None:
        table = self.table()
        backup_array = self.SECTORS - gpt.GPT_RESERVED_SECTORS

        self.assertIn(backup_array, table)
        self.assertEqual(table[2], table[backup_array])
        self.assertEqual(len(table[2]), gpt.GPT_ENTRY_COUNT * gpt.GPT_ENTRY_SIZE)

    def test_one_partition_and_the_rest_unused(self) -> None:
        entries = self.table()[2]
        entry = entries[: gpt.GPT_ENTRY_SIZE]

        self.assertEqual(uuid.UUID(bytes_le=entry[:16]), gpt.GPT_TYPE_ESP)

        first, last, attributes = struct.unpack("<QQQ", entry[32:56])
        self.assertEqual(first, self.FIRST)
        self.assertEqual(last, self.SECTORS - 1 - gpt.GPT_RESERVED_SECTORS)
        self.assertEqual(attributes, 0)
        self.assertEqual(entry[56:128].decode("utf-16-le").rstrip("\0"), "BOOT")

        # A slot of no type is unused, which is how the array says it holds one partition.
        self.assertEqual(entries[gpt.GPT_ENTRY_SIZE :], bytes(127 * gpt.GPT_ENTRY_SIZE))

    def test_guids_are_the_same_every_build_and_different_from_each_other(self) -> None:
        entry = self.table()[2][: gpt.GPT_ENTRY_SIZE]
        disk = uuid.UUID(bytes_le=self.table()[1][56:72])
        partition = uuid.UUID(bytes_le=entry[16:32])

        self.assertNotEqual(disk, partition)
        self.assertEqual(disk, gpt.stable_guid("disk", VOLUME_SERIAL))
        self.assertNotEqual(disk, gpt.stable_guid("disk", "00000000"))


class SeveralPartitionsTest(unittest.TestCase):
    """What tools/mkdiskimage.py asks for: one ESP and two volumes on one disk."""

    SECTORS = 460800

    def entries(self) -> list:
        return [
            gpt.Partition(2048, 98304, gpt.GPT_TYPE_ESP, "BOOT", "424f4f54"),
            gpt.Partition(100352, 133120, gpt.GPT_TYPE_DATA, "DESKTOPOS", "9ea9a1d0"),
            gpt.Partition(233472, 133120, gpt.GPT_TYPE_DATA, "Data", "44415441"),
        ]

    def test_every_partition_is_described_in_order(self) -> None:
        table = dict(gpt.guid_partition_table(self.SECTORS, self.entries(), "44544f50"))
        array = table[2]

        for index, wanted in enumerate(self.entries()):
            entry = array[index * gpt.GPT_ENTRY_SIZE : (index + 1) * gpt.GPT_ENTRY_SIZE]
            self.assertEqual(uuid.UUID(bytes_le=entry[:16]), wanted.kind)

            first, last, _ = struct.unpack("<QQQ", entry[32:56])
            self.assertEqual(first, wanted.first_lba)
            self.assertEqual(last, wanted.first_lba + wanted.sectors - 1)
            self.assertEqual(entry[56:128].decode("utf-16-le").rstrip("\0"), wanted.label)

        self.assertEqual(array[3 * gpt.GPT_ENTRY_SIZE :], bytes(125 * gpt.GPT_ENTRY_SIZE))

    def test_partitions_have_identifiers_of_their_own(self) -> None:
        table = dict(gpt.guid_partition_table(self.SECTORS, self.entries(), "44544f50"))
        array = table[2]
        identifiers = {array[i * gpt.GPT_ENTRY_SIZE + 16 : i * gpt.GPT_ENTRY_SIZE + 32] for i in range(3)}

        self.assertEqual(len(identifiers), 3)

    def test_a_partition_outside_the_tables_is_refused(self) -> None:
        # Into the last 33 sectors, where the backup header and array live.
        beyond = [gpt.Partition(2048, self.SECTORS - 2048, gpt.GPT_TYPE_DATA, "TooBig", "1")]
        with self.assertRaises(ValueError):
            gpt.guid_partition_table(self.SECTORS, beyond, "44544f50")

    def start(self) -> bytearray:
        """The first sectors of the disk, which is all read_partitions is given."""
        table = dict(gpt.guid_partition_table(self.SECTORS, self.entries(), "44544f50"))
        start = bytearray((gpt.GPT_RESERVED_SECTORS + 1) * gpt.SECTOR_SIZE)
        for lba in (0, 1, 2):
            start[lba * gpt.SECTOR_SIZE : lba * gpt.SECTOR_SIZE + len(table[lba])] = table[lba]
        return start

    def test_the_table_reads_back(self) -> None:
        wanted = [
            (entry.label, entry.first_lba * gpt.SECTOR_SIZE, entry.sectors * gpt.SECTOR_SIZE)
            for entry in self.entries()
        ]
        self.assertEqual(gpt.read_partitions(bytes(self.start())), wanted)

    def test_a_damaged_table_is_not_read(self) -> None:
        for at in (gpt.SECTOR_SIZE, gpt.SECTOR_SIZE + 40, 2 * gpt.SECTOR_SIZE + 33):
            start = self.start()
            start[at] ^= 0xFF
            self.assertIsNone(gpt.read_partitions(bytes(start)), at)

    def test_a_disk_without_one_is_not_read(self) -> None:
        self.assertIsNone(gpt.read_partitions(bytes(len(self.start()))))


if __name__ == "__main__":
    unittest.main()
