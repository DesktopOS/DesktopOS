#!/usr/bin/env python3
"""Tests for the disk assembler's partition table and placement.

What is inside a partition is the format's business and is tested with the format. What is tested
here is the disk: that each volume lands where the table says it does, byte for byte, and that the
table describes partitions that do not run into one another.
"""

from __future__ import annotations

import importlib.util
import tempfile
import unittest
from pathlib import Path


def load(name: str):
    path = Path(__file__).with_name(name)
    spec = importlib.util.spec_from_file_location(name.removesuffix(".py"), path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


mkimage = load("mkimage.py")
SECTOR = mkimage.SECTOR_SIZE


def entries(record: bytes) -> list[dict]:
    found = []
    for index in range(4):
        at = 446 + index * 16
        entry = record[at : at + 16]
        if not entry[4]:
            continue

        found.append(
            {
                "bootable": entry[0] == 0x80,
                "type": entry[4],
                "first": int.from_bytes(entry[8:12], "little"),
                "sectors": int.from_bytes(entry[12:16], "little"),
            }
        )

    return found


class ImageTest(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.addCleanup(self.directory.cleanup)

    def part(self, name: str, sectors: int, fill: int) -> tuple[str, bytes]:
        data = bytes([fill]) * (sectors * SECTOR)
        path = self.root / name
        path.write_bytes(data)
        return str(path), data

    def build(self, sizes=(3, 5, 7), extra=None) -> tuple[bytes, list[bytes]]:
        boot, one = self.part("boot", sizes[0], 0x11)
        system, two = self.part("system", sizes[1], 0x22)
        scratch, three = self.part("scratch", sizes[2], 0x33)
        output = self.root / "Desktop.img"

        arguments = [
            "--output",
            str(output),
            "--boot",
            boot,
            "--system",
            system,
            "--scratch",
            scratch,
            "--no-boot-code",
        ]
        arguments += extra or []

        import sys

        argv = sys.argv
        sys.argv = ["mkimage.py", *arguments]
        try:
            self.assertEqual(mkimage.main(), 0)
        finally:
            sys.argv = argv

        return output.read_bytes(), [one, two, three]

    def test_three_partitions_of_the_right_kinds(self) -> None:
        image, _ = self.build()
        table = entries(image[:SECTOR])

        self.assertEqual(len(table), 3)
        self.assertEqual(image[510:512], b"\x55\xaa")
        self.assertEqual(table[0]["type"], mkimage.PARTITION_TYPE_FAT32_LBA)
        self.assertEqual(table[1]["type"], mkimage.PARTITION_TYPE_DESKTOPFS)
        self.assertEqual(table[2]["type"], mkimage.PARTITION_TYPE_DESKTOPFS)

        # Only what firmware reads is marked bootable. The two behind it are volumes.
        self.assertTrue(table[0]["bootable"])
        self.assertFalse(table[1]["bootable"])
        self.assertFalse(table[2]["bootable"])

    def test_each_partition_holds_exactly_what_it_was_given(self) -> None:
        image, sources = self.build()
        for entry, source in zip(entries(image[:SECTOR]), sources):
            at = entry["first"] * SECTOR
            self.assertEqual(image[at : at + len(source)], source)
            self.assertEqual(entry["sectors"] * SECTOR, len(source))

    def test_partitions_are_aligned_and_do_not_overlap(self) -> None:
        image, _ = self.build()
        table = entries(image[:SECTOR])

        end = 0
        for entry in table:
            at = entry["first"] * SECTOR
            self.assertEqual(at % mkimage.ALIGNMENT, 0, "a partition begins off a megabyte")
            self.assertGreaterEqual(at, end, "a partition runs into the one before it")
            end = at + entry["sectors"] * SECTOR

        # And the first one leaves the gap boot code goes in.
        self.assertGreaterEqual(table[0]["first"] * SECTOR, mkimage.ALIGNMENT)
        self.assertLessEqual(len(image), end + mkimage.ALIGNMENT)

    def test_a_partition_larger_than_a_megabyte_still_aligns_the_next(self) -> None:
        image, sources = self.build(sizes=(3000, 2, 2))
        table = entries(image[:SECTOR])
        for entry in table:
            self.assertEqual((entry["first"] * SECTOR) % mkimage.ALIGNMENT, 0)

        at = table[1]["first"] * SECTOR
        self.assertEqual(image[at : at + len(sources[1])], sources[1])

    def test_without_boot_code_the_record_is_only_a_table(self) -> None:
        image, _ = self.build()
        self.assertEqual(image[:446], bytes(446))

    def test_a_partial_sector_is_refused(self) -> None:
        boot = self.root / "ragged"
        boot.write_bytes(b"x" * (SECTOR + 1))
        system, _ = self.part("system", 2, 0x22)
        scratch, _ = self.part("scratch", 2, 0x33)

        import sys

        argv = sys.argv
        sys.argv = [
            "mkimage.py",
            "--output",
            str(self.root / "out.img"),
            "--boot",
            str(boot),
            "--system",
            system,
            "--scratch",
            scratch,
            "--no-boot-code",
        ]
        try:
            self.assertEqual(mkimage.main(), 1)
        finally:
            sys.argv = argv


if __name__ == "__main__":
    unittest.main()
