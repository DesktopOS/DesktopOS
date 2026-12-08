#!/usr/bin/env python3
"""Test the empty FAT32 volume mkfat writes on the running system (EmptyVolume in services/fatfs/fat.cpp): its fields
are read back here by Microsoft's specification, and mtools lists it, writes a file to it and reads the file.

Run with the path of the fatvolume-tool program, which services/fatfs/emptyvolume_test.cpp builds for the build
machine."""

from __future__ import annotations

import os
import struct
import subprocess
import sys
import tempfile
import unittest

PROGRAM = ""

MEGABYTE = 1024 * 1024
GIGABYTE = 1024 * MEGABYTE
SERIAL = 0x44544F50
TIME = 946684800


class Boot:
    """The boot block's fields, at the offsets the specification gives."""

    def __init__(self, block: bytes) -> None:
        self.bytes_per_sector, self.per_cluster, self.reserved, self.fats, root_entries, total16 = struct.unpack_from(
            "<HBHBHH", block, 11
        )
        self.hidden, self.sectors, self.per_fat = struct.unpack_from("<III", block, 28)
        self.root, self.fsinfo, self.backup = struct.unpack_from("<IHH", block, 44)
        self.serial = struct.unpack_from("<I", block, 67)[0]
        self.label = block[71:82]
        self.valid = (root_entries, total16, block[21], block[66], block[82:90], block[510:512]) == (
            0,
            0,
            0xF8,
            0x29,
            b"FAT32   ",
            b"\x55\xaa",
        )
        self.data = self.reserved + self.fats * self.per_fat
        self.clusters = (self.sectors - self.data) // self.per_cluster


class EmptyVolume(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.directory.name, "volume.img")

    def tearDown(self) -> None:
        self.directory.cleanup()

    def make(self, size: int, block: int = 512, first: int = 2048, label: str = "Test", stale: bool = False) -> str:
        with open(self.path, "wb") as handle:
            handle.truncate(size)
            if stale:
                handle.write(b"\xff" * 4 * MEGABYTE)
        arguments = [str(block), str(size // block), str(first), label, f"{SERIAL:x}", str(TIME)]
        result = subprocess.run([PROGRAM, self.path, *arguments], capture_output=True, text=True, check=True)
        return result.stdout.strip()

    def read(self, offset: int, size: int) -> bytes:
        with open(self.path, "rb") as handle:
            handle.seek(offset)
            return handle.read(size)

    def mtools(self, program: str, *arguments: str) -> str:
        environment = dict(os.environ, MTOOLS_SKIP_CHECK="1", TZ="UTC")
        result = subprocess.run(
            [program, "-i", self.path, *arguments], capture_output=True, text=True, env=environment, check=False
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def check(self, size: int, block: int, cluster: int) -> None:
        written = int(self.make(size, block, stale=True))
        boot = Boot(self.read(0, block))
        self.assertTrue(boot.valid)
        self.assertEqual((boot.bytes_per_sector, boot.per_cluster * block), (block, cluster))
        self.assertEqual((boot.sectors, boot.hidden, boot.serial), (size // block, 2048, SERIAL))
        self.assertEqual((boot.label, boot.root, boot.fats), (b"TEST       ", 2, 2))
        self.assertGreaterEqual(boot.clusters, 65525)
        self.assertGreaterEqual(boot.per_fat * block, (boot.clusters + 2) * 4)
        self.assertEqual(boot.data % boot.per_cluster, 0)
        self.assertEqual(written, boot.data + boot.per_cluster)

        # The backup, and the hints beside both: every cluster but the root directory's is free.
        self.assertEqual(self.read(boot.backup * block, block), self.read(0, block))
        hints = self.read(boot.fsinfo * block, block)
        self.assertEqual(self.read((boot.backup + boot.fsinfo) * block, block), hints)
        self.assertEqual((hints[:4], hints[484:488], hints[508:512]), (b"RRaA", b"rrAa", b"\x00\x00\x55\xaa"))
        self.assertEqual(struct.unpack_from("<II", hints, 488), (boot.clusters - 1, 3))

        # Both FATs, which hold the root directory's one cluster and nothing of what was there before, and that cluster,
        # which holds the label.
        fat = struct.pack("<III", 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF)
        fat += bytes(boot.per_fat * block - len(fat))
        self.assertEqual(self.read(boot.reserved * block, len(fat)), fat)
        self.assertEqual(self.read((boot.reserved + boot.per_fat) * block, len(fat)), fat)
        root = self.read(boot.data * block, cluster)
        self.assertEqual((root[:12], root[32:]), (b"TEST       \x08", bytes(cluster - 32)))

    def test_layout(self) -> None:
        # The cluster sizes the specification gives.
        self.check(64 * MEGABYTE, 512, 512)
        self.check(512 * MEGABYTE, 512, 4096)
        self.check(8 * GIGABYTE, 512, 4096)
        self.check(12 * GIGABYTE, 512, 8192)
        self.check(20 * GIGABYTE, 512, 16384)
        self.check(100 * GIGABYTE, 512, 32768)
        self.check(512 * MEGABYTE, 4096, 4096)

    def test_bounds(self) -> None:
        self.assertEqual(self.make(32 * MEGABYTE), "too small")
        self.assertNotEqual(self.make(34 * MEGABYTE), "too small")
        self.assertEqual(self.make(256 * MEGABYTE, block=4096), "too small")
        self.assertNotEqual(self.make(258 * MEGABYTE, block=4096), "too small")

        # Just past where the specification changes to clusters of 4096 bytes, of which there are too few.
        self.assertNotEqual(self.make(261 * MEGABYTE), "too small")
        self.assertGreaterEqual(Boot(self.read(0, 512)).clusters, 65525)

    def test_labels(self) -> None:
        self.make(64 * MEGABYTE, label="")
        boot = Boot(self.read(0, 512))
        self.assertEqual(boot.label, b"NO NAME    ")
        self.assertEqual(self.read(boot.data * 512, 512), bytes(512))
        for label in ("twelve chars", "a/b", "a.b", "a:b", "Café", " a", "a ", "no name"):
            self.assertEqual(self.make(64 * MEGABYTE, label=label), "no label", label)
        for label in ("my disk", "ELEVENCHARS", "A-B_C"):
            self.make(64 * MEGABYTE, label=label)
            self.assertEqual(Boot(self.read(0, 512)).label, label.upper().encode().ljust(11))

    def test_mtools(self) -> None:
        for size in (64 * MEGABYTE, 512 * MEGABYTE):
            self.make(size, stale=True)
            listed = self.mtools("mdir", "::")
            self.assertIn("is TEST", listed)
            self.assertIn("4454-4F50", listed)
            source = os.path.join(self.directory.name, "source")
            with open(source, "wb") as handle:
                handle.write(os.urandom(3 * MEGABYTE))
            self.mtools("mmd", "::/A directory")
            self.mtools("mcopy", source, "::/A directory/A long file name.bin")
            back = os.path.join(self.directory.name, "back")
            self.mtools("mcopy", "-n", "::/A directory/A long file name.bin", back)
            with open(source, "rb") as first, open(back, "rb") as second:
                self.assertEqual(first.read(), second.read())
            os.remove(back)


if __name__ == "__main__":
    PROGRAM = sys.argv[1]
    unittest.main(argv=sys.argv[:1])
