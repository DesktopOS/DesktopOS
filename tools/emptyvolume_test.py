#!/usr/bin/env python3
"""Test that the C++ empty volume, which mkdesktopfs writes on the running system, is the one tools/mkdesktopfs.py makes
with no entries, byte for byte, and that its reader finds it sound.

Run with the path of the emptyvolume-test program, which services/desktopfs/emptyvolume_test.cpp builds for the build
machine."""

from __future__ import annotations

import importlib.util
import mmap
import os
import subprocess
import sys
import tempfile
import unittest
import uuid as uuidlib
from pathlib import Path


def load(name: str):
    path = Path(__file__).with_name(name)
    spec = importlib.util.spec_from_file_location(name.removesuffix(".py"), path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


desktopfs = load("desktopfs.py")
writer = load("mkdesktopfs.py")
crypto = load("crypto.py")

PROGRAM = ""

IDENTITY = uuidlib.UUID("0f1e2d3c-4b5a-4968-8796-a5b4c3d2e1f0")
WHEN = 1798761600

# An encrypted volume's key, and what emptyvolume_test.cpp puts in its key area.
KEY = bytes((at * 37 + 11) & 0xFF for at in range(crypto.XTS_KEY_SIZE))
KEYS = b"the key area of an empty volume"


class EmptyVolumeTest(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()

    def tearDown(self) -> None:
        self.directory.cleanup()

    def written(self, blocks: int, label: str, encrypted: bool, flags: int) -> str:
        output = os.path.join(self.directory.name, "volume")
        subprocess.run(
            [PROGRAM, output, str(blocks), label, IDENTITY.hex, str(WHEN), str(flags)]
            + ([KEY.hex()] if encrypted else []),
            check=True,
        )
        return output

    def expected(self, blocks: int, label: str, encrypted: bool, flags: int):
        # As mkdesktopfs.py's main makes a volume: twice, since the free map describes the volume holding it.
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        cipher = crypto.Xts(KEY) if encrypted else None
        shared = (False, False, True, cipher, 1, KEYS, flags)
        _, occupancy = writer.build(blocks, root, label, IDENTITY, WHEN, None, *shared)
        image, settled = writer.build(blocks, root, label, IDENTITY, WHEN, occupancy, *shared)
        self.assertEqual(settled, occupancy)
        return image

    def check(self, blocks: int, label: str = "FORMATTED", encrypted: bool = False, flags: int = 0) -> None:
        output = self.written(blocks, label, encrypted, flags)
        records = Path(output).read_bytes()
        expected = self.expected(blocks, label, encrypted, flags)

        # The C++ side writes each block the volume uses as its number, eight bytes, then its contents; the writer here
        # writes the same blocks, the root areas' unused slots among them.
        size = 8 + desktopfs.BLOCK_SIZE
        self.assertEqual(len(records) % size, 0)
        written: dict[int, bytes] = {}
        for at in range(0, len(records), size):
            number = int.from_bytes(records[at : at + 8], "little")
            self.assertNotIn(number, written)
            written[number] = records[at + 8 : at + size]

        root = desktopfs.ROOT_AREA_BLOCKS
        roots = set(range(root)) | set(range(blocks - root, blocks))
        self.assertEqual(set(written), set(expected.written) | roots)
        for block in sorted(written):
            at = block * desktopfs.BLOCK_SIZE
            self.assertEqual(
                written[block],
                expected[at : at + desktopfs.BLOCK_SIZE],
                f"block {block} of a {blocks}-block volume differs",
            )

        # Every block past the root area is mirrored, if the volume mirrors, its copy holding the same bytes as stored.
        distance = desktopfs.mirror_distance(blocks)
        if distance:
            primaries = [block for block in written if root <= block < distance]
            self.assertTrue(primaries)
            for block in primaries:
                self.assertEqual(written.get(block + distance), written[block], f"block {block}'s copy differs")

        # Read back as the running system reads it, from a volume of the full size with the rest free: the blocks put
        # where they belong in a file grown to that size, which leaves it sparse, and mapped rather than read.
        with open(output, "r+b") as handle:
            handle.truncate(0)
            handle.truncate(blocks * desktopfs.BLOCK_SIZE)
            for block, contents in written.items():
                handle.seek(block * desktopfs.BLOCK_SIZE)
                handle.write(contents)
            handle.flush()
            with mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as volume:
                reader = writer.Volume(volume, keys={1: KEY} if encrypted else None)
                self.assertEqual(reader.check(), [])
                self.assertEqual(reader.key_area, KEYS if encrypted else None)
                self.assertEqual(reader.uuid, IDENTITY)
                self.assertEqual(reader.label, label)
                self.assertEqual(reader.blocks_used, len(written))
                self.assertEqual(reader.mirror, distance)
                self.assertEqual(reader.flags, flags)
                del reader

    def test_the_smallest_volume(self) -> None:
        self.check(writer.MINIMUM_BLOCKS)

    def test_a_map_of_one_block(self) -> None:
        self.check(16384)

    def test_a_map_ending_part_way_through_a_byte(self) -> None:
        # Two map blocks, so a tree of one level, and a last byte with three bits that describe nothing.
        self.check(32768 + 5)

    def test_a_map_two_levels_deep(self) -> None:
        self.check(desktopfs.FANOUT * 32768 + 1)

    @unittest.skipUnless(crypto.available(), "OpenSSL's libcrypto is not on this machine")
    def test_encrypted(self) -> None:
        self.check(writer.MINIMUM_BLOCKS, encrypted=True)
        self.check(32768 + 5, encrypted=True)

    def test_a_user_volume(self) -> None:
        self.check(16384, flags=desktopfs.VOLUME_USER)

    def test_labels(self) -> None:
        self.check(1024, "")
        self.check(1024, "Ünïcödé")
        self.check(1024, "L" * desktopfs.LABEL_SIZE)

    def test_too_small(self) -> None:
        result = subprocess.run(
            [
                PROGRAM,
                os.path.join(self.directory.name, "volume"),
                str(writer.MINIMUM_BLOCKS - 1),
                "",
                IDENTITY.hex,
                "0",
                "0",
            ],
            capture_output=True,
        )
        self.assertEqual(result.returncode, 1)


if __name__ == "__main__":
    PROGRAM = sys.argv[1]
    unittest.main(argv=sys.argv[:1])
