#!/usr/bin/env python3
"""Test the image writer's partition tables, sector arithmetic and accepted paths.
Filesystem construction is delegated to mtools."""

from __future__ import annotations

import binascii
import importlib.util
import struct
import unittest
import uuid
from pathlib import Path


def load_writer():
    path = Path(__file__).with_name("mkfatimage.py")
    spec = importlib.util.spec_from_file_location("mkfatimage", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


writer = load_writer()


class MasterBootRecordTest(unittest.TestCase):
    def test_one_bootable_fat32_partition(self) -> None:
        record = writer.master_boot_record(2048, 129024)

        self.assertEqual(len(record), writer.SECTOR_SIZE)
        self.assertEqual(record[510:512], b"\x55\xaa")

        status, type_ = record[446], record[450]
        first, sectors = struct.unpack("<II", record[454:462])
        self.assertEqual(status, writer.BOOTABLE)
        self.assertEqual(type_, writer.PARTITION_TYPE_FAT32_LBA)
        self.assertEqual(first, 2048)
        self.assertEqual(sectors, 129024)

    def test_only_the_first_entry_is_used(self) -> None:
        record = writer.master_boot_record(2048, 129024)

        self.assertEqual(record[0:446], bytes(446))
        self.assertEqual(record[462:510], bytes(48))

    def test_chs_saturates_past_what_it_can_express(self) -> None:
        # 2048 is head 32, sector 33 of cylinder 0, with the sector field one-based.
        self.assertEqual(writer.chs(2048), bytes([32, 33, 0]))

        # Past 1023 cylinders the field cannot say where it is, and the convention is to say so
        # rather than to wrap.
        beyond = writer.HEADS * writer.SECTORS_PER_TRACK * 1024
        self.assertEqual(writer.chs(beyond), b"\xfe\xff\xff")


class GuidPartitionTableTest(unittest.TestCase):
    # A 64 MiB disk with the partition at the usual megabyte, which is what the boot disk is.
    SECTORS = 131072
    FIRST = 2048

    def table(self) -> dict[int, bytes]:
        sectors = self.SECTORS - writer.GPT_RESERVED_SECTORS - self.FIRST
        return dict(
            writer.guid_partition_table(
                self.SECTORS, self.FIRST, sectors, writer.GPT_TYPE_ESP, "BOOT", writer.VOLUME_SERIAL
            )
        )

    def header_checksum_holds(self, header: bytes) -> bool:
        """The checksum covers the header alone, with its own field zeroed."""
        stated = int.from_bytes(header[16:20], "little")
        return binascii.crc32(header[:16] + bytes(4) + header[20 : writer.GPT_HEADER_SIZE]) == stated

    def test_protective_record_covers_the_whole_disk(self) -> None:
        record = self.table()[0]

        self.assertEqual(record[510:512], b"\x55\xaa")
        self.assertEqual(record[450], writer.PARTITION_TYPE_PROTECTIVE)

        first, sectors = struct.unpack("<II", record[454:462])
        self.assertEqual(first, 1)
        self.assertEqual(sectors, self.SECTORS - 1)

        # Not bootable: nothing reads a protective record to start a machine.
        self.assertEqual(record[446], 0)

    def test_header_describes_itself_and_its_backup(self) -> None:
        table = self.table()
        header = table[1]

        self.assertEqual(header[:8], writer.GPT_SIGNATURE)
        self.assertEqual(len(header), writer.GPT_HEADER_SIZE)
        self.assertTrue(self.header_checksum_holds(header))

        my, alternate, first_usable, last_usable = struct.unpack("<QQQQ", header[24:56])
        self.assertEqual(my, 1)
        self.assertEqual(alternate, self.SECTORS - 1)
        self.assertEqual(first_usable, 34)
        self.assertEqual(last_usable, self.SECTORS - 1 - writer.GPT_RESERVED_SECTORS)

        entry_lba, count, size, checksum = struct.unpack("<QIII", header[72:92])
        self.assertEqual(entry_lba, 2)
        self.assertEqual(count, writer.GPT_ENTRY_COUNT)
        self.assertEqual(size, writer.GPT_ENTRY_SIZE)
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
        self.assertEqual(struct.unpack("<Q", backup[72:80])[0], self.SECTORS - 1 - writer.GPT_RESERVED_SECTORS + 1)
        self.assertEqual(primary[80:92], backup[80:92])

    def test_both_copies_of_the_array_are_the_same(self) -> None:
        table = self.table()
        backup_array = self.SECTORS - writer.GPT_RESERVED_SECTORS

        self.assertIn(backup_array, table)
        self.assertEqual(table[2], table[backup_array])
        self.assertEqual(len(table[2]), writer.GPT_ENTRY_COUNT * writer.GPT_ENTRY_SIZE)

    def test_one_partition_and_the_rest_unused(self) -> None:
        entries = self.table()[2]
        entry = entries[: writer.GPT_ENTRY_SIZE]

        self.assertEqual(uuid.UUID(bytes_le=entry[:16]), writer.GPT_TYPE_ESP)

        first, last, attributes = struct.unpack("<QQQ", entry[32:56])
        self.assertEqual(first, self.FIRST)
        self.assertEqual(last, self.SECTORS - 1 - writer.GPT_RESERVED_SECTORS)
        self.assertEqual(attributes, 0)
        self.assertEqual(entry[56:128].decode("utf-16-le").rstrip("\0"), "BOOT")

        # A slot of no type is unused, which is how the array says it holds one partition.
        self.assertEqual(entries[writer.GPT_ENTRY_SIZE :], bytes(127 * writer.GPT_ENTRY_SIZE))

    def test_guids_are_the_same_every_build_and_different_from_each_other(self) -> None:
        entry = self.table()[2][: writer.GPT_ENTRY_SIZE]
        disk = uuid.UUID(bytes_le=self.table()[1][56:72])
        partition = uuid.UUID(bytes_le=entry[16:32])

        self.assertNotEqual(disk, partition)
        self.assertEqual(disk, writer.stable_guid("disk", writer.VOLUME_SERIAL))
        self.assertNotEqual(disk, writer.stable_guid("disk", "00000000"))


class PathRuleTest(unittest.TestCase):
    def test_canonical_paths(self) -> None:
        self.assertIsNone(writer.path_error("/Apps/Test"))
        self.assertIsNone(writer.path_error("/Libraries/libc++.so"))

        invalid = (
            "Desktop/Apps/Test",
            "/",
            "/Desktop/Apps/",
            "/Desktop//Test",
            "/Desktop/./Test",
            "/Desktop/../Test",
            "/Desktop/Apps/Tést",
        )
        for path in invalid:
            with self.subTest(path=path):
                self.assertIsNotNone(writer.path_error(path))


class FixtureTest(unittest.TestCase):
    def test_every_sector_says_which_sector_it_is(self) -> None:
        data = writer.fixture(4)

        self.assertEqual(len(data), 4 * writer.SECTOR_SIZE)
        for number in range(4):
            sector = data[number * writer.SECTOR_SIZE : (number + 1) * writer.SECTOR_SIZE]
            with self.subTest(sector=number):
                self.assertEqual(sector[0:8], b"DTOPDISK")
                self.assertEqual(struct.unpack("<Q", sector[8:16])[0], number)
            self.assertEqual(set(sector[16:]), {number & 0xFF})


class SerialTest(unittest.TestCase):
    def test_serial_is_exactly_eight_hexadecimal_digits(self) -> None:
        self.assertIsNone(writer.serial_error(writer.VOLUME_SERIAL))
        self.assertIsNone(writer.serial_error("0123abcd"))

        for serial in ("", "1234567", "123456789", "1234567g", "0x123456"):
            with self.subTest(serial=serial):
                self.assertIsNotNone(writer.serial_error(serial))


if __name__ == "__main__":
    unittest.main()
