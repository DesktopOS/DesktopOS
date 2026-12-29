#!/usr/bin/env python3
"""Test what the partition layer writes to a GUID partition table: a layout a program asks for, a first-boot image's
last partition taking the rest of a larger disk, and a primary table made again from the backup. Images are made with
tools/gpt.py and read back here, so the C++ rules in services/volumes/guidtable.cpp are checked against a second
implementation.

Run with the path of the guidtable-tool program, which services/volumes/guidtable_test.cpp builds for the build
machine."""

from __future__ import annotations

import binascii
import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import uuid
from pathlib import Path


def load(name: str):
    path = Path(__file__).with_name(name)
    spec = importlib.util.spec_from_file_location(name.removesuffix(".py"), path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


gpt = load("gpt.py")

PROGRAM = ""

SECTOR = gpt.SECTOR_SIZE
MEGABYTE = 1024 * 1024 // SECTOR
ARRAY_SECTORS = gpt.GPT_ENTRY_SECTORS


class Table:
    """One copy of a GPT, read and checked."""

    def __init__(self, image: bytes, at: int) -> None:
        header = image[at * SECTOR : at * SECTOR + gpt.GPT_HEADER_SIZE]
        if header[:8] != gpt.GPT_SIGNATURE:
            raise ValueError(f"no header at {at}")
        (
            _,
            size,
            crc,
            _,
            self.my_lba,
            self.alternate_lba,
            self.first_usable,
            self.last_usable,
        ) = struct.unpack_from("<IIII QQQQ", header, 8)
        self.disk_guid = uuid.UUID(bytes_le=header[56:72])
        self.entry_lba, count, entry_size, entries_crc = struct.unpack_from("<QIII", header, 72)
        checked = bytearray(header[:size])
        checked[16:20] = bytes(4)
        if binascii.crc32(bytes(checked)) != crc:
            raise ValueError(f"the header at {at} does not check")
        self.array = image[self.entry_lba * SECTOR : self.entry_lba * SECTOR + count * entry_size]
        if binascii.crc32(self.array) != entries_crc:
            raise ValueError(f"the array the header at {at} names does not check")
        self.entries = []
        for index in range(count):
            entry = self.array[index * entry_size : (index + 1) * entry_size]
            if any(entry[:16]):
                first, last = struct.unpack_from("<QQ", entry, 32)
                self.entries.append((uuid.UUID(bytes_le=entry[16:32]), first, last))


class OnAnImage(unittest.TestCase):
    """A disk image to run the tool on."""

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.directory.name, "disk.img")

    def tearDown(self) -> None:
        self.directory.cleanup()

    def image(self, first_boot: bool, sectors: int, grown: int) -> None:
        """A disk of a system partition and a data partition, the data one first-boot if asked, of `sectors`, written
        to a disk `grown` sectors larger. As tools/mkdiskimage.py makes one, the data partition ends a megabyte before
        the image does, which holds the backup table."""
        partitions = [
            gpt.Partition(MEGABYTE, 4 * MEGABYTE, gpt.GPT_TYPE_DATA, "System", "system"),
            gpt.Partition(
                5 * MEGABYTE,
                3 * MEGABYTE,
                gpt.GPT_TYPE_DATA,
                "Data",
                "data",
                unique=gpt.GPT_FIRST_BOOT if first_boot else None,
            ),
        ]
        with open(self.path, "wb") as handle:
            handle.truncate(sectors * SECTOR)
            for lba, data in gpt.guid_partition_table(sectors, partitions, "disk"):
                handle.seek(lba * SECTOR)
                handle.write(data)
            handle.truncate((sectors + grown) * SECTOR)

    def run_tool(self, *arguments: str) -> str:
        result = subprocess.run([PROGRAM, self.path, *arguments], capture_output=True, text=True, check=True)
        return result.stdout.strip()

    def read(self) -> bytes:
        with open(self.path, "rb") as handle:
            return handle.read()


class TakingTheDisk(OnAnImage):
    def test_takes_the_disk(self) -> None:
        sectors = 9 * MEGABYTE
        grown = 100 * MEGABYTE + 17
        self.image(True, sectors, grown)
        before = Table(self.read(), 1)

        self.assertEqual(self.run_tool(), "took")
        image = self.read()
        disk = sectors + grown
        primary = Table(image, 1)
        backup = Table(image, disk - 1)

        # Both copies say the same, and each names the other.
        self.assertEqual(primary.array, backup.array)
        self.assertEqual((primary.alternate_lba, backup.alternate_lba), (disk - 1, 1))
        self.assertEqual(backup.entry_lba, disk - 1 - ARRAY_SECTORS)
        self.assertEqual(primary.last_usable, disk - 2 - ARRAY_SECTORS)
        self.assertEqual(backup.last_usable, primary.last_usable)
        self.assertEqual(primary.disk_guid, before.disk_guid)

        # The system partition is as it was; the data partition ends on the last megabyte before the backup, under a
        # random GUID.
        self.assertEqual(primary.entries[0], before.entries[0])
        unique, first, last = primary.entries[1]
        self.assertEqual(first, 5 * MEGABYTE)
        self.assertEqual(last + 1, (primary.last_usable + 1) // MEGABYTE * MEGABYTE)
        self.assertNotEqual(unique, gpt.GPT_FIRST_BOOT)
        self.assertEqual(unique.version, 4)

        # The protective MBR covers the disk.
        self.assertEqual(struct.unpack_from("<I", image, 446 + 12)[0], disk - 1)

        # Done once: the partition is no longer a first-boot one.
        self.assertEqual(self.run_tool(), "nothing")
        self.assertEqual(self.read(), image)

    def test_room_for_a_megabyte(self) -> None:
        # The backup table takes the megabyte after the partition, until the disk has room for it past that.
        self.image(True, 9 * MEGABYTE, ARRAY_SECTORS)
        before = self.read()
        self.assertEqual(self.run_tool(), "nothing")
        self.assertEqual(self.read(), before)

        self.image(True, 9 * MEGABYTE, ARRAY_SECTORS + 1)
        self.assertEqual(self.run_tool(), "took")
        self.assertEqual(Table(self.read(), 1).entries[1][2] + 1, 9 * MEGABYTE)

    def test_only_a_first_boot_partition(self) -> None:
        self.image(False, 9 * MEGABYTE, 64 * MEGABYTE)
        before = self.read()
        self.assertEqual(self.run_tool(), "nothing")
        self.assertEqual(self.read(), before)

    def test_restores_the_primary(self) -> None:
        sectors = 9 * MEGABYTE
        grown = 32 * MEGABYTE
        self.image(True, sectors, grown)
        self.assertEqual(self.run_tool(), "took")
        taken = self.read()

        # A stop part way through writing the primary: the array changed and the header not.
        with open(self.path, "r+b") as handle:
            handle.seek(2 * SECTOR + 40)
            handle.write(b"\xff" * 8)

        self.assertEqual(self.run_tool(), "restored\nnothing")
        self.assertEqual(self.read(), taken)

    def test_leaves_another_layout(self) -> None:
        # A primary whose array is at block 3 rather than 2: a table that checks, which other tools may write, and which
        # is not taken for a damaged one and replaced from the backup.
        self.image(True, 9 * MEGABYTE, 32 * MEGABYTE)
        with open(self.path, "r+b") as handle:
            handle.seek(SECTOR)
            header = bytearray(handle.read(SECTOR))
            handle.seek(2 * SECTOR)
            array = handle.read(ARRAY_SECTORS * SECTOR)
            handle.seek(3 * SECTOR)
            handle.write(array)
            struct.pack_into("<Q", header, 72, 3)
            size = struct.unpack_from("<I", header, 12)[0]
            struct.pack_into("<I", header, 16, 0)
            struct.pack_into("<I", header, 16, binascii.crc32(bytes(header[:size])))
            handle.seek(SECTOR)
            handle.write(header)
        before = self.read()
        self.assertEqual(Table(before, 1).entry_lba, 3)

        self.assertEqual(self.run_tool(), "another layout")
        self.assertEqual(self.read(), before)


class LayingOut(OnAnImage):
    """The partitions are (unique GUID, first sector, sectors, name)."""

    SECTORS = 64 * MEGABYTE
    NEW = uuid.UUID("5a0b7a9e-5d0c-4c1f-8f6e-0d3f9b1c2a44")
    DISK = uuid.UUID("0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f0")

    def setUp(self) -> None:
        super().setUp()
        self.image(False, self.SECTORS, 0)
        self.system, self.data = (unique for unique, _, _ in Table(self.read(), 1).entries)

    def lay(self, partitions, disk: uuid.UUID | None = None, kind: uuid.UUID = gpt.GPT_TYPE_DATA) -> str:
        arguments = ["lay", str(disk) if disk else "-"]
        for unique, first, sectors, name in partitions:
            arguments += [str(kind), str(unique), str(first), str(sectors), name]
        return self.run_tool(*arguments)

    def assert_laid_out(self, partitions) -> Table:
        """Both copies check, agree, and hold exactly the partitions, in the array's order."""
        image = self.read()
        disk = len(image) // SECTOR
        primary = Table(image, 1)
        backup = Table(image, disk - 1)
        self.assertEqual(primary.array, backup.array)
        self.assertEqual((primary.alternate_lba, backup.alternate_lba), (disk - 1, 1))
        self.assertEqual((primary.entry_lba, backup.entry_lba), (2, disk - 1 - ARRAY_SECTORS))
        self.assertEqual(primary.last_usable, disk - 2 - ARRAY_SECTORS)
        self.assertEqual(
            primary.entries, [(unique, first, first + sectors - 1) for unique, first, sectors, _ in partitions]
        )
        shown = self.run_tool("show").splitlines()
        self.assertEqual(shown, [f"{unique} {name}" for unique, _, _, name in partitions])
        return primary

    def assert_refused(self, partitions, reason: str, **options) -> None:
        before = self.read()
        self.assertIn(reason, self.lay(partitions, **options))
        self.assertEqual(self.read(), before)

    def test_changes(self) -> None:
        before = Table(self.read(), 1)
        system = (self.system, MEGABYTE, 4 * MEGABYTE, "System")
        data = (self.data, 5 * MEGABYTE, 3 * MEGABYTE, "Data")

        # A new one, and the last one longer and renamed, with a character outside the first plane.
        data = (self.data, 5 * MEGABYTE, 10 * MEGABYTE, "Café 💾")
        new = (self.NEW, 20 * MEGABYTE, 8 * MEGABYTE, "x" * 36)
        self.assertEqual(self.lay([system, new, data]), "laid out")
        after = self.assert_laid_out([system, data, new])
        self.assertEqual(after.disk_guid, before.disk_guid)

        # One gone leaves the others where they were in the array, and the next new one takes its place.
        self.assertEqual(self.lay([new, system]), "laid out")
        after = self.assert_laid_out([system, new])
        self.assertEqual(after.array[128:256], bytes(128))
        again = (uuid.uuid4(), 5 * MEGABYTE, MEGABYTE, "")
        self.assertEqual(self.lay([system, new, again]), "laid out")
        self.assert_laid_out([system, again, new])

        # None at all.
        self.assertEqual(self.lay([]), "laid out")
        self.assert_laid_out([])

    def test_apple_types(self) -> None:
        name = "Data"
        for kind, apple in (
            (gpt.GPT_TYPE_APPLE_BOOT, True),
            (gpt.GPT_TYPE_APPLE_APFS, True),
            (uuid.UUID("48465300-0000-11aa-aa11-00306543ecac"), True),
            (gpt.GPT_TYPE_DATA, False),
            (gpt.GPT_TYPE_ESP, False),
        ):
            with self.subTest(kind=kind):
                self.assertEqual(
                    self.lay([(self.NEW, MEGABYTE, MEGABYTE, name)], disk=self.DISK, kind=kind), "laid out"
                )
                self.assertEqual(self.run_tool("show"), f"{self.NEW} {name}" + (" Apple's" if apple else ""))

    def test_new_table(self) -> None:
        with open(self.path, "r+b") as handle:
            handle.write(b"\xa5" * 64 * SECTOR)
        self.assert_refused([], "no partition table")

        first = 2 + ARRAY_SECTORS
        whole = (self.NEW, first, self.SECTORS - 2 * ARRAY_SECTORS - 3, "Whole")
        self.assertEqual(self.lay([whole], disk=self.DISK), "laid out")
        table = self.assert_laid_out([whole])
        self.assertEqual(table.disk_guid, self.DISK)
        self.assertEqual(table.first_usable, first)

        # The protective MBR is the one tools/gpt.py writes, but for the cylinder, head and sector it ends at, which
        # says only that they cannot be told.
        record = bytearray(self.read()[:SECTOR])
        self.assertEqual(record[451:454], b"\xff\xff\xff")
        self.image(False, self.SECTORS, 0)
        protective = self.read()[:SECTOR]
        record[451:454] = protective[451:454]
        self.assertEqual(bytes(record), protective)

    def test_refuses(self) -> None:
        system = (self.system, MEGABYTE, 4 * MEGABYTE, "System")
        data = (self.data, 5 * MEGABYTE, 3 * MEGABYTE, "Data")
        self.assert_refused([system, (self.data, 6 * MEGABYTE, 3 * MEGABYTE, "Data")], "start somewhere else")
        self.assert_refused([system, (self.data, 5 * MEGABYTE, 2 * MEGABYTE, "Data")], "shorter")
        self.assert_refused([system, (self.data, 5 * MEGABYTE, 0, "Data")], "")
        self.assert_refused([system, data, (self.NEW, 7 * MEGABYTE, MEGABYTE, "")], "overlap")
        self.assert_refused([system, data, (self.NEW, 1, MEGABYTE, "")], "outside")
        self.assert_refused([system, data, (self.NEW, 60 * MEGABYTE, 4 * MEGABYTE, "")], "outside")
        self.assert_refused([system, data, (self.NEW, 60 * MEGABYTE, 2**64 - 1, "")], "outside")
        self.assert_refused([system, data, (self.NEW, 60 * MEGABYTE, 0, "")], "empty")
        self.assert_refused([system, data, (self.NEW, 60 * MEGABYTE, MEGABYTE, "x" * 37)], "too long")
        self.assert_refused([system, data, (self.data, 60 * MEGABYTE, MEGABYTE, "")], "")
        self.assert_refused([data], "no type", kind=uuid.UUID(int=0))
        many = [(uuid.uuid4(), (10 * MEGABYTE) + at, 1, "") for at in range(129)]
        self.assert_refused(many, "no room")


if __name__ == "__main__":
    PROGRAM = sys.argv[1]
    unittest.main(argv=sys.argv[:1])
