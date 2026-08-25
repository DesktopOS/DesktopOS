#!/usr/bin/env python3
"""Tests for the volume image writer's partition table and path rules.

The FAT interior is mtools' to get right and is not tested here. What is tested is everything this
writer decides for itself: the master boot record, the sector arithmetic that places the partition,
and which paths it will accept.
"""

from __future__ import annotations

import importlib.util
import struct
import unittest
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


class PathRuleTest(unittest.TestCase):
    def test_canonical_paths(self) -> None:
        self.assertIsNone(writer.path_error("/Desktop/Apps/Test"))
        self.assertIsNone(writer.path_error("/Desktop/Libraries/libc++.so"))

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
