#!/usr/bin/env python3
"""Test desktopfs image construction, hashing and rejection of corrupt images."""

from __future__ import annotations

import functools
import importlib.util
import os
import random
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock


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


class CheckTest(unittest.TestCase):
    """XXH3-128 of whole blocks, against what `xxh128sum` prints for them, high half first.

    The running system verifies these checks as it reads, so a disagreeing C++ side would fail to mount rather than read
    wrong bytes, but without saying which side was wrong. These pin this side.
    """

    def test_vectors(self) -> None:
        for check in (desktopfs.check, desktopfs.check_in_python):
            self.assertEqual(check(bytes(desktopfs.BLOCK_SIZE)), 0x3EE8DC4F9E7EE49593D76FE148C689BA)
            self.assertEqual(check(bytes(range(256)) * 16), 0x03916578969F7A66EB4B7C3707879151)

    def test_the_library_and_python_agree(self) -> None:
        # The same function twice where the machine has no libxxhash.
        source = random.Random(1)
        for _ in range(50):
            block = source.randbytes(desktopfs.BLOCK_SIZE)
            self.assertEqual(desktopfs.check(block), desktopfs.check_in_python(block))

    def test_the_halves_are_stored_low_first(self) -> None:
        value = desktopfs.check(bytes(desktopfs.BLOCK_SIZE))
        self.assertEqual(desktopfs.check_bytes(value)[:8], (value & desktopfs.MASK).to_bytes(8, "little"))

    def test_a_pointer_keeps_its_flags_and_key_apart(self) -> None:
        packed = desktopfs.pack_pointer(12345, (7 << 64) | 9, 678, flags=0xABCD, key=3)
        self.assertEqual(desktopfs.unpack_pointer(packed), (12345, (7 << 64) | 9, 678, 0xABCD, 3))


class LayoutTest(unittest.TestCase):
    def test_levels_match_the_walk(self) -> None:
        self.assertEqual(desktopfs.levels_for(0), 0)
        self.assertEqual(desktopfs.levels_for(1), 0)
        self.assertEqual(desktopfs.levels_for(2), 1)
        self.assertEqual(desktopfs.levels_for(desktopfs.FANOUT), 1)
        self.assertEqual(desktopfs.levels_for(desktopfs.FANOUT + 1), 2)
        self.assertEqual(desktopfs.levels_for(desktopfs.FANOUT**2), 2)
        self.assertEqual(desktopfs.levels_for(desktopfs.FANOUT**2 + 1), 3)

    def test_records_are_aligned_and_hold_the_name(self) -> None:
        for name in (b"a", b"ab", b"abcdefgh", b"x" * 255):
            length = desktopfs.record_length(name)
            self.assertEqual(length % 8, 0)
            self.assertGreaterEqual(length, desktopfs.DIRECTORY_RECORD_SIZE + len(name))
            self.assertLess(length, desktopfs.DIRECTORY_RECORD_SIZE + len(name) + 8)

    def test_a_pointer_block_holds_no_header(self) -> None:
        # The walk indexes a node by shifting, which is only true while the fanout is a power of two
        # and the whole block is pointers.
        self.assertEqual(desktopfs.FANOUT * desktopfs.POINTER_SIZE, desktopfs.BLOCK_SIZE)
        self.assertEqual(desktopfs.FANOUT & (desktopfs.FANOUT - 1), 0)


class ImageTest(unittest.TestCase):
    SIZE = 8 * 1024 * 1024

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.addCleanup(self.directory.cleanup)

    def source(self, name: str, data: bytes) -> str:
        path = self.root / name
        path.write_bytes(data)
        return str(path)

    def build(self, **kinds) -> writer.Volume:
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        for path, entry in kinds.get("entries", []):
            self.assertIsNone(writer.place(root, path, entry))

        image, occupancy = writer.build(
            self.SIZE // desktopfs.BLOCK_SIZE, root, "T", writer.uuidlib.UUID(int=1), 0, None
        )
        image, settled = writer.build(
            self.SIZE // desktopfs.BLOCK_SIZE, root, "T", writer.uuidlib.UUID(int=1), 0, occupancy
        )
        self.assertEqual(settled, occupancy, "the layout has to settle in one pass")
        return writer.Volume(bytes(image))

    def file(self, data: bytes, mode: int | None = None) -> writer.Entry:
        entry = writer.Entry(desktopfs.TYPE_FILE, mode)
        entry.data = data
        return entry

    def mode(self, volume: writer.Volume, number: int) -> int:
        return volume.header(number).mode

    def test_an_empty_volume_is_sound(self) -> None:
        volume = self.build()
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.entries(desktopfs.OBJECT_ROOT), [])

    def test_a_tree_round_trips(self) -> None:
        volume = self.build(
            entries=[
                ("/Apps/one", self.file(b"first", writer.PROGRAM_MODE)),
                ("/Apps/two", self.file(b"second")),
                ("/Apps/private", self.file(b"third", 0o600)),
                ("/Settings/System/Boot.json", self.file(b"{}")),
            ]
        )
        self.assertEqual(volume.check(), [])

        names = {name: (obj, kind, flags) for name, obj, kind, flags in volume.entries(desktopfs.OBJECT_ROOT)}
        self.assertEqual(sorted(names), ["Apps", "Settings"])

        apps = names["Apps"][0]
        inside = {name: (obj, kind, flags) for name, obj, kind, flags in volume.entries(apps)}
        self.assertEqual(sorted(inside), ["one", "private", "two"])
        self.assertEqual(self.mode(volume, inside["one"][0]), 0o755)
        self.assertEqual(self.mode(volume, inside["two"][0]), 0o644)
        self.assertEqual(self.mode(volume, inside["private"][0]), 0o600)
        self.assertEqual(self.mode(volume, apps), 0o755)
        self.assertEqual(self.mode(volume, desktopfs.OBJECT_ROOT), 0o755)
        self.assertEqual(volume.read(volume.header(inside["one"][0])), b"first")
        self.assertEqual(volume.read(volume.header(inside["two"][0])), b"second")

    def test_each_object_names_its_parent(self) -> None:
        volume = self.build(entries=[("/Apps/one", self.file(b"first"))])
        apps = volume.entries(desktopfs.OBJECT_ROOT)[0][1]
        one = volume.entries(apps)[0][1]
        self.assertEqual(volume.header(desktopfs.OBJECT_ROOT).parent, desktopfs.OBJECT_ROOT)
        self.assertEqual(volume.header(apps).parent, desktopfs.OBJECT_ROOT)
        self.assertEqual(volume.header(one).parent, apps)
        self.assertEqual(volume.header(one).born, 1)
        self.assertEqual(volume.header(one).modified, 0)

    def test_a_file_is_found_by_path_as_the_volume_matches_names(self) -> None:
        volume = self.build(entries=[("/Logs/System.log", self.file(b"kept"))])
        self.assertEqual(volume.file("/logs/SYSTEM.LOG"), b"kept")
        with self.assertRaises(SystemExit):
            volume.file("/Logs/Previous.log")
        with self.assertRaises(SystemExit):
            volume.file("/Logs")

    def test_a_file_larger_than_one_node_round_trips(self) -> None:
        # Past FANOUT blocks, so the object has two levels and the walk descends twice. This is the
        # case a one-level tree passes and a wrong shift does not.
        data = os.urandom(desktopfs.BLOCK_SIZE * (desktopfs.FANOUT + 3))
        volume = self.build(entries=[("/big", self.file(data))])
        self.assertEqual(volume.check(), [])

        (name, obj, _, _) = volume.entries(desktopfs.OBJECT_ROOT)[0]
        self.assertEqual(name, "big")
        header = volume.header(obj)
        self.assertEqual(header.levels, 2)
        self.assertEqual(volume.read(header), data)

    def test_a_directory_larger_than_one_block_round_trips(self) -> None:
        # Long names, so the records spill past one block and the reader has to stop at the end of
        # each rather than running into the padding of the next.
        entries = [(f"/{'n' * 200}{index:03d}", self.file(b"x")) for index in range(64)]
        volume = self.build(entries=entries)
        self.assertEqual(volume.check(), [])
        self.assertEqual(len(volume.entries(desktopfs.OBJECT_ROOT)), 64)

    def test_names_are_unique(self) -> None:
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        self.assertIsNone(writer.place(root, "/a", self.file(b"1")))
        self.assertIsNotNone(writer.place(root, "/a", self.file(b"2")))

    def test_names_that_differ_only_in_case_are_refused(self) -> None:
        # The runtime folds case when it matches a name, so a directory holding both would
        # leave the second unreachable. Nothing on a sealed volume reaches the create path that
        # refuses this at run time, which is why the tool has to.
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        self.assertIsNone(writer.place(root, "/Apps/Echo", self.file(b"1")))
        self.assertIsNotNone(writer.place(root, "/Apps/echo", self.file(b"2")))
        self.assertIsNotNone(writer.place(root, "/Apps/ECHO", self.file(b"3")))

        # Including a directory along the way, which would otherwise be made a second time under
        # the other spelling.
        self.assertIsNotNone(writer.place(root, "/apps/Hello", self.file(b"4")))
        self.assertEqual(sorted(root.children), ["Apps"])
        self.assertEqual(sorted(root.children["Apps"].children), ["Echo"])

    def test_an_image_holding_a_case_collision_is_caught(self) -> None:
        # Placed past place(), which is the only way to build one, so that --check is known to
        # catch an image this tool did not write.
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        root.children["Echo"] = self.file(b"1")
        root.children["echo"] = self.file(b"2")

        image, occupancy = writer.build(
            self.SIZE // desktopfs.BLOCK_SIZE, root, "T", writer.uuidlib.UUID(int=1), 0, None
        )
        image, _ = writer.build(self.SIZE // desktopfs.BLOCK_SIZE, root, "T", writer.uuidlib.UUID(int=1), 0, occupancy)

        complaints = writer.Volume(bytes(image)).check()
        self.assertTrue(any("differ only in case" in complaint for complaint in complaints), complaints)

    def test_folding_matches_the_runtime(self) -> None:
        # Simple case folding, as user-include/filesystem/name.h compares: one character to one.
        self.assertEqual(writer.fold("Echo"), writer.fold("echo"))
        self.assertEqual(writer.fold("A-Z_0.9"), "a-z_0.9")
        self.assertEqual(writer.fold("\u00c9t\u00c9"), "\u00e9t\u00e9")
        self.assertEqual(writer.fold("\u212a"), "k")
        self.assertEqual(writer.fold("\u00df"), "\u00df")

    def test_a_file_cannot_also_be_a_directory(self) -> None:
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        self.assertIsNone(writer.place(root, "/a", self.file(b"1")))
        self.assertIsNotNone(writer.place(root, "/a/b", self.file(b"2")))

    def test_paths_are_refused_before_they_reach_the_image(self) -> None:
        for path in ("relative", "/", "/trailing/", "//empty", "/./here", "/../up", "/eé"):
            self.assertIsNotNone(writer.path_error(path), path)
        for path in ("/a", "/a/b", "/A_b.c-d"):
            self.assertIsNone(writer.path_error(path), path)


class SealTest(ImageTest):
    """The digest, which answers the one question a pointer's check cannot."""

    def sealed_image(self, sealed: bool = True) -> bytes:
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        writer.place(root, "/Apps/one", self.file(b"first"))
        writer.place(root, "/big", self.file(b"z" * (desktopfs.BLOCK_SIZE * 3)))
        blocks = self.SIZE // desktopfs.BLOCK_SIZE
        image, occupancy = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, None, sealed)
        image, _ = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, occupancy, sealed)
        return bytes(image)

    def test_an_unsealed_volume_says_so(self) -> None:
        volume = writer.Volume(self.sealed_image(sealed=False))
        self.assertFalse(volume.sealed)
        self.assertEqual(volume.check(), [])

    def test_a_sealed_volume_matches_itself(self) -> None:
        volume = writer.Volume(self.sealed_image())
        self.assertTrue(volume.sealed)
        self.assertEqual(volume.check(), [])

    def test_a_sealed_volume_mirrors_nothing(self) -> None:
        # It is written again rather than repaired.
        volume = writer.Volume(self.sealed_image())
        self.assertEqual(volume.mirror, 0)
        self.assertFalse(volume.features & desktopfs.FEATURE_MIRRORED)

    def test_a_sealed_volume_checks_with_sha256(self) -> None:
        volume = writer.Volume(self.sealed_image())
        number = volume.entries(desktopfs.OBJECT_ROOT)[1][1]
        block, digest, _, _ = volume.header(number).root
        self.assertEqual(digest, desktopfs.seal_check(volume.block(block)))
        self.assertNotEqual(digest, desktopfs.check(volume.block(block)))

    def test_a_changed_block_fails_its_check(self) -> None:
        # Every block below the checkpoint is named by a pointer whose SHA-256 a changed block cannot match, which is
        # what lets the seal cover only the superblock and the checkpoint.
        image = bytearray(self.sealed_image())
        volume = writer.Volume(bytes(image))
        block = volume.walk(volume.header(volume.entries(desktopfs.OBJECT_ROOT)[1][1]))[0]
        image[block * desktopfs.BLOCK_SIZE + 64] ^= 0xFF

        faults = writer.Volume(bytes(image)).check()
        self.assertTrue(any("does not match its pointer" in fault for fault in faults), faults)

    def test_the_seal_catches_a_changed_superblock(self) -> None:
        # The label, which no pointer covers, under a superblock check made to match.
        image = bytearray(self.sealed_image())
        image[desktopfs.SUPERBLOCK.size - desktopfs.DIGEST_SIZE - 80] ^= 0x01
        superblock = bytes(image[: desktopfs.BLOCK_SIZE])
        check = desktopfs.check_except(superblock, desktopfs.SUPERBLOCK_CHECK_OFFSET)
        image[desktopfs.SUPERBLOCK_CHECK_OFFSET : desktopfs.SUPERBLOCK_CHECK_OFFSET + 16] = desktopfs.check_bytes(check)

        faults = writer.Volume(bytes(image)).check()
        self.assertTrue(any("sealed with" in fault for fault in faults), faults)

    def test_the_seal_does_not_cover_itself(self) -> None:
        # The digest is computed with its own field and the superblock's check read as zeroes, so writing the digest
        # does not invalidate it, which is what makes sealing possible.
        image = self.sealed_image()
        volume = writer.Volume(image)
        self.assertEqual(desktopfs.seal(image[: desktopfs.BLOCK_SIZE], volume.checkpoint_block), volume.sealed)


class FitTest(ImageTest):
    """A sealed volume sized to what it holds, which is the least volume its own free map allows."""

    def tree(self, data: bytes) -> writer.Entry:
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        writer.place(root, "/Apps/one", self.file(b"first"))
        writer.place(root, "/big", self.file(data))
        return root

    def fitted(self, root: writer.Entry, compress: bool = False) -> writer.Volume:
        blocks = writer.fitted_blocks(root, compress)
        image, occupancy = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, None, True, compress)
        image, settled = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, occupancy, True, compress)
        self.assertEqual(settled, occupancy)
        return writer.Volume(bytes(image))

    def test_a_fitted_volume_has_no_free_blocks(self) -> None:
        for count in (0, 1, desktopfs.FANOUT + 3):
            volume = self.fitted(self.tree(b"z" * (desktopfs.BLOCK_SIZE * count)))
            self.assertEqual(volume.check(), [])
            self.assertTrue(volume.sealed)
            self.assertEqual(volume.blocks_used, volume.blocks, count)

    def test_one_block_fewer_does_not_hold_it(self) -> None:
        root = self.tree(b"z" * (desktopfs.BLOCK_SIZE * 5))
        blocks = writer.fitted_blocks(root, False)
        with self.assertRaises(SystemExit):
            writer.build(blocks - 1, root, "T", writer.uuidlib.UUID(int=1), 0, None, True)

    def test_a_free_map_longer_than_a_block_is_counted(self) -> None:
        # Past this many blocks the map takes a second block, which the volume has to hold too. The
        # file is zeros, so remembering the check of a block keeps this quick.
        root = self.tree(bytes(desktopfs.BLOCK_SIZE * desktopfs.BLOCK_SIZE * 8))
        with mock.patch.object(writer, "check", functools.lru_cache(maxsize=None)(writer.check)):
            volume = self.fitted(root)
            self.assertEqual(volume.check(), [])
        self.assertEqual(volume.blocks_used, volume.blocks)
        self.assertGreater(volume.blocks, desktopfs.BLOCK_SIZE * 8)

    def test_compression_is_what_is_fitted(self) -> None:
        root = self.tree(b"z" * (desktopfs.BLOCK_SIZE * 64))
        volume = self.fitted(root, compress=True)
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.blocks_used, volume.blocks)
        self.assertLess(volume.blocks, 64)

    def test_compressed_chunks_read_back(self) -> None:
        # Compressible chunks, one that is not, and a short last chunk: each chunk is compressed only where that saves a
        # block, and every one reads back as written.
        data = (
            b"z" * desktopfs.CHUNK_SIZE + os.urandom(desktopfs.CHUNK_SIZE) + b"y" * desktopfs.CHUNK_SIZE + b"tail" * 300
        )
        volume = self.fitted(self.tree(data), compress=True)
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.file("/big"), data)
        number = next(obj for name, obj, _, _ in volume.entries(desktopfs.OBJECT_ROOT) if name == "big")
        header = volume.header(number)
        self.assertTrue(header.compressed)
        flags = [pointer[3] for pointer in volume.pointers(header)[:: desktopfs.CHUNK_BLOCKS]]
        self.assertEqual([desktopfs.stored_of(flag) for flag in flags], [1, 0, 1, 0])

    def test_a_file_no_chunk_of_which_shrinks_is_not_compressed(self) -> None:
        volume = self.fitted(self.tree(os.urandom(desktopfs.CHUNK_SIZE * 2)), compress=True)
        self.assertEqual(volume.check(), [])
        number = next(obj for name, obj, _, _ in volume.entries(desktopfs.OBJECT_ROOT) if name == "big")
        self.assertFalse(volume.header(number).compressed)


class CheckerTest(ImageTest):
    """The checker refusing what it should refuse. Without these, "sound" says nothing."""

    def corrupted(self, image: bytes, block: int, offset: int = 0) -> writer.Volume:
        data = bytearray(image)
        data[block * desktopfs.BLOCK_SIZE + offset] ^= 0xFF
        return writer.Volume(bytes(data))

    def sound_image(self) -> bytes:
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        writer.place(root, "/Apps/one", self.file(b"first"))
        writer.place(root, "/big", self.file(b"y" * (desktopfs.BLOCK_SIZE * 3)))
        blocks = self.SIZE // desktopfs.BLOCK_SIZE
        image, occupancy = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, None)
        image, _ = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, occupancy)
        return bytes(image)

    def test_a_sound_image_is_accepted(self) -> None:
        self.assertEqual(writer.Volume(self.sound_image()).check(), [])

    @staticmethod
    def rewritten(image: bytearray, volume: writer.Volume, header: desktopfs.Header, data: bytes) -> bytes:
        """Writes `data` over the one block a structure's root names, and over its copy if it is mirrored, and returns
        the structure's header with the root's check to match."""
        block, _, birth, flags = header.root
        size = desktopfs.BLOCK_SIZE
        places = [block]
        if flags & desktopfs.POINTER_MIRRORED:
            places.append(desktopfs.partner_of(block, volume.mirror))
        for at in places:
            image[at * size : (at + 1) * size] = data
        return header._replace(root=(block, desktopfs.check(bytes(data)), birth, flags)).pack()

    @staticmethod
    def newest(volume: writer.Volume) -> list[int]:
        """The byte offsets of the newest checkpoint's two copies, at the start and at the end."""
        slot = desktopfs.CHECKPOINT_FIRST + (volume.generation % desktopfs.CHECKPOINT_COUNT)
        return [desktopfs.root_block(volume.blocks, slot, end) * desktopfs.BLOCK_SIZE for end in (False, True)]

    def test_a_torn_checkpoint_falls_back_to_its_copy_and_is_not_a_fault(self) -> None:
        # What a machine that stopped in the middle of writing a checkpoint, or a bad sector under one, leaves behind:
        # the copy in the other root area is used, and the slot is reported, not counted against the volume.
        image = bytearray(self.sound_image())
        volume = writer.Volume(bytes(image))
        image[self.newest(volume)[0] + 40] ^= 0xFF

        volume = writer.Volume(bytes(image))
        self.assertEqual(volume.check(), [])
        self.assertTrue(any("does not match its check" in note for note in volume.notes), volume.notes)

    def test_a_damaged_superblock_is_caught(self) -> None:
        volume = self.corrupted(self.sound_image(), desktopfs.SUPERBLOCK_BLOCK, 40)
        self.assertTrue(any("superblock" in fault for fault in volume.check()))

    def test_a_damaged_start_is_read_from_the_end(self) -> None:
        # The superblock and every checkpoint slot at the start spoiled, as one bad patch of a device would: the
        # copies at the end hold the volume.
        image = bytearray(self.sound_image())
        for block in range(desktopfs.ROOT_AREA_BLOCKS):
            image[block * desktopfs.BLOCK_SIZE + 16] ^= 0xFF

        volume = writer.Volume(bytes(image))
        self.assertEqual(volume.label, "T")
        self.assertEqual(volume.file("/Apps/one"), b"first")

    def test_metadata_is_mirrored_and_file_data_is_not(self) -> None:
        # Directories, link targets, the volume's own structures and every node above a file's lowest are written twice,
        # the copy at the block's partner holding the same bytes; a file's data and the nodes naming it are not.
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        writer.place(root, "/Apps/one", self.file(b"first"))
        writer.place(root, "/large", self.file(b"x" * (desktopfs.BLOCK_SIZE * (desktopfs.FANOUT + 1))))
        link = writer.Entry(desktopfs.TYPE_SYMLINK)
        link.data = b"/Apps/one"
        writer.place(root, "/link", link)
        blocks = self.SIZE // desktopfs.BLOCK_SIZE
        _, occupancy = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, None)
        image, _ = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, occupancy)
        volume = writer.Volume(bytes(image))
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.mirror, desktopfs.mirror_distance(blocks))
        self.assertTrue(volume.features & desktopfs.FEATURE_MIRRORED)

        def mirrored(pointer: tuple) -> bool:
            if not pointer[3] & desktopfs.POINTER_MIRRORED:
                return False
            self.assertEqual(volume.block(desktopfs.partner_of(pointer[0], volume.mirror)), volume.block(pointer[0]))
            return True

        named = {name: number for name, number, _, _ in volume.entries(desktopfs.OBJECT_ROOT)}
        for header in (volume.table, volume.objects, volume.map, volume.header(desktopfs.OBJECT_ROOT)):
            self.assertTrue(mirrored(header.root))
        self.assertTrue(mirrored(volume.header(named["link"]).root))

        # Two levels: the root node above the lowest two, which name the data.
        large = volume.header(named["large"])
        self.assertEqual(large.levels, 2)
        self.assertTrue(mirrored(large.root))
        lowest = [desktopfs.unpack_pointer(volume.block(large.root[0]), at * desktopfs.POINTER_SIZE) for at in range(2)]
        self.assertFalse(any(pointer[3] & desktopfs.POINTER_MIRRORED for pointer in lowest))
        self.assertFalse(any(pointer[3] & desktopfs.POINTER_MIRRORED for pointer in volume.pointers(large)))

    def test_a_file_with_holes_stays_sparse(self) -> None:
        # A terabyte long, holding a block at each end and two in the middle: what was written comes back as written,
        # and the holes as holes, which take no blocks and no nodes.
        size = 1 << 40
        last = size // desktopfs.BLOCK_SIZE - 1
        held = {0: b"a" * desktopfs.BLOCK_SIZE, 70000: b"b" * 100 + bytes(3996), 70001: b"c" * 4096, last: b"d" * 4096}
        volume = self.build(entries=[("/Disk.img", self.file(writer.Sparse(size, dict(held))))])
        self.assertEqual(volume.check(), [])

        named = {name: number for name, number, _, _ in volume.entries(desktopfs.OBJECT_ROOT)}
        header = volume.header(named["Disk.img"])
        self.assertEqual(header.size, size)
        self.assertEqual(header.levels, desktopfs.levels_for(last + 1))
        self.assertEqual([index for index, _ in volume.present(header)], sorted(held))

        again = volume.tree().children["Disk.img"].data
        self.assertIsInstance(again, writer.Sparse)
        self.assertEqual((again.size, again.blocks), (size, held))

    def test_a_damaged_mirrored_block_is_read_from_its_copy(self) -> None:
        image = self.sound_image()
        volume = writer.Volume(image)
        directory = volume.header(desktopfs.OBJECT_ROOT).root[0]

        faults = self.corrupted(image, directory).check()
        self.assertTrue(any(f"block {directory} does not match" in fault for fault in faults), faults)
        self.assertFalse(any("copy of" in fault for fault in faults), faults)
        self.assertEqual(self.corrupted(image, directory).file("/Apps/one"), b"first")

    def test_a_damaged_copy_is_caught(self) -> None:
        image = self.sound_image()
        volume = writer.Volume(image)
        directory = volume.header(desktopfs.OBJECT_ROOT).root[0]
        copy = desktopfs.partner_of(directory, volume.mirror)

        damaged = self.corrupted(image, copy)
        faults = damaged.check()
        self.assertTrue(any(f"copy of data block {directory} at block {copy}" in fault for fault in faults), faults)
        self.assertEqual(damaged.file("/Apps/one"), b"first")

    def test_a_damaged_data_block_is_caught(self) -> None:
        image = self.sound_image()
        volume = writer.Volume(image)
        blocks = volume.walk(volume.header(volume.entries(desktopfs.OBJECT_ROOT)[1][1]))
        damaged = self.corrupted(image, blocks[1])
        self.assertTrue(any("does not match its pointer" in fault for fault in damaged.check()))

    def test_a_free_map_that_disagrees_is_caught(self) -> None:
        # Built with a map that says nothing is in use and every check above it correct, so only the accounting is
        # wrong. Corrupting the map's bytes in place would only test the pointer checks, which are tested above.
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        writer.place(root, "/Apps/one", self.file(b"first"))
        blocks = self.SIZE // desktopfs.BLOCK_SIZE
        image, _ = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, bytearray((blocks + 7) // 8))

        faults = writer.Volume(bytes(image)).check()
        self.assertTrue(any("the free map calls it free" in fault for fault in faults), faults)

    def checkpointed(self, data: bytes, change) -> bytes:
        """The image with `change(image, checkpoint)` applied to both copies of the newest checkpoint, where
        `checkpoint` is the copy's offset, and each copy's check made to match."""
        image = bytearray(data)
        volume = writer.Volume(data)
        for at in self.newest(volume):
            change(image, at)
            block = bytes(image[at : at + desktopfs.BLOCK_SIZE])
            check = desktopfs.check_except(block, desktopfs.CHECKPOINT_CHECK_OFFSET)
            image[at + desktopfs.CHECKPOINT_CHECK_OFFSET : at + desktopfs.CHECKPOINT_CHECK_OFFSET + 16] = (
                desktopfs.check_bytes(check)
            )
        return bytes(image)

    # Where a checkpoint keeps its count of used blocks and the first block of its intent log.
    USED = 56
    LOG = 64

    def recounted(self, data: bytes, change: int) -> bytes:
        """The image with its newest checkpoint's count of used blocks changed and its check made to match."""
        volume = writer.Volume(data)

        def recount(image: bytearray, at: int) -> None:
            image[at + self.USED : at + self.USED + 8] = (volume.blocks_used + change).to_bytes(8, "little")

        return self.checkpointed(data, recount)

    def with_log(self, data: bytes, records: int) -> bytes:
        """The image with its newest checkpoint naming an intent log, as a commit leaves it: a block marked used in the
        map, the map's check and the count of used blocks to match. With `records`, the block holds a log block of that
        many records changing nothing; without, it holds what it held."""
        image = bytearray(data)
        volume = writer.Volume(data)
        size = desktopfs.BLOCK_SIZE

        # The map is one block at this size, named by the root of its header.
        self.assertEqual(volume.map.levels, 0)
        root = volume.map.root[0]
        bitmap = bytearray(image[root * size : (root + 1) * size])
        head = max(block for block in range(volume.blocks) if not bitmap[block // 8] & (1 << (block % 8)))
        bitmap[head // 8] |= 1 << (head % 8)
        mapped = self.rewritten(image, volume, volume.map, bytes(bitmap))

        def naming(image: bytearray, at: int) -> None:
            image[at + desktopfs.CHECKPOINT_MAP_OFFSET : at + desktopfs.CHECKPOINT_MAP_OFFSET + 128] = mapped
            image[at + self.USED : at + self.USED + 8] = (volume.blocks_used + 1).to_bytes(8, "little")
            image[at + self.LOG : at + self.LOG + 8] = head.to_bytes(8, "little")

        image = bytearray(self.checkpointed(bytes(image), naming))

        if records:
            # object, size, modified, kind, flags, mode, count, each with no pointers
            record = desktopfs.OBJECT_ROOT.to_bytes(8, "little") + bytes(32)
            body = record * records
            log = bytearray(size)
            desktopfs.LOG_HEADER.pack_into(
                log, 0, desktopfs.LOG_MAGIC, volume.generation, 0, head - 1, bytes(16), records, len(body)
            )
            log[desktopfs.LOG_HEADER.size : desktopfs.LOG_HEADER.size + len(body)] = body
            check = desktopfs.check_except(bytes(log), desktopfs.LOG_CHECK_OFFSET)
            log[desktopfs.LOG_CHECK_OFFSET : desktopfs.LOG_CHECK_OFFSET + 16] = desktopfs.check_bytes(check)
            image[head * size : (head + 1) * size] = log

        return bytes(image)

    def test_an_intent_log_with_nothing_in_it_is_accepted(self) -> None:
        volume = writer.Volume(self.with_log(self.sound_image(), 0))
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.logged(), 0)
        self.assertFalse(any("reached by nothing" in note for note in volume.notes), volume.notes)

    def test_records_in_an_intent_log_are_noted_and_refuse_an_update(self) -> None:
        image = self.with_log(self.sound_image(), 2)
        volume = writer.Volume(image)
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.logged(), 2)
        self.assertTrue(any("intent log holds 2" in note for note in volume.notes), volume.notes)

        # Rebuilding from the checkpoint would lose them.
        path = self.root / "Logged.img"
        path.write_bytes(image)
        tool = Path(__file__).with_name("mkdesktopfs.py")
        result = subprocess.run(
            [sys.executable, str(tool), "--update", str(path), "--offset", "0"], capture_output=True, text=True
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("intent log", result.stderr)
        self.assertEqual(path.read_bytes(), image)

    def test_a_checkpoint_that_miscounts_is_caught(self) -> None:
        faults = writer.Volume(self.recounted(self.sound_image(), 1)).check()
        self.assertTrue(any("blocks are used" in fault for fault in faults), faults)

    def test_blocks_nothing_reaches_are_noted_and_not_faults(self) -> None:
        # What a volume stopped part way through a commit can leave behind: a block marked used, counted, and reached by
        # nothing (services/storage.md#removed-open-files). That is wasted space, not damage.
        root = writer.Entry(desktopfs.TYPE_DIRECTORY)
        writer.place(root, "/Apps/one", self.file(b"first"))
        blocks = self.SIZE // desktopfs.BLOCK_SIZE
        _, occupancy = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, None)
        spare = blocks - desktopfs.ROOT_AREA_BLOCKS - 1
        occupancy[spare // 8] |= 1 << (spare % 8)
        image, _ = writer.build(blocks, root, "T", writer.uuidlib.UUID(int=1), 0, occupancy)

        volume = writer.Volume(self.recounted(bytes(image), 1))
        self.assertEqual(volume.check(), [])
        self.assertTrue(any("1 more are reached by nothing" in note for note in volume.notes), volume.notes)

    def test_a_checkpoint_damaged_in_both_copies_is_not_believed(self) -> None:
        image = bytearray(self.sound_image())
        volume = writer.Volume(bytes(image))

        # The generation stays, so each copy still claims to be the newest; only their contents rot.
        for at in self.newest(volume):
            image[at + 40] ^= 0xFF

        # There is no older generation on a freshly written volume, so the only checkpoint is now unreadable and the
        # mount has to refuse rather than use it.
        with self.assertRaises(SystemExit):
            writer.Volume(bytes(image))

    def test_an_image_with_no_readable_checkpoint_is_refused(self) -> None:
        image = bytearray(self.sound_image())
        blocks = len(image) // desktopfs.BLOCK_SIZE
        for end in (False, True):
            for slot in range(desktopfs.CHECKPOINT_COUNT):
                at = desktopfs.root_block(blocks, desktopfs.CHECKPOINT_FIRST + slot, end) * desktopfs.BLOCK_SIZE
                image[at : at + 8] = (0).to_bytes(8, "little")

        with self.assertRaises(SystemExit):
            writer.Volume(bytes(image))

    def test_something_that_is_not_a_volume_is_refused(self) -> None:
        with self.assertRaises(SystemExit):
            writer.Volume(bytes(self.SIZE))

    def test_every_block_is_born_in_the_first_generation(self) -> None:
        volume = writer.Volume(self.sound_image())
        headers = [volume.table, volume.objects, volume.map] + [
            volume.header(obj) for _, obj, _, _ in volume.entries(2)
        ]
        self.assertEqual({header.root[2] for header in headers}, {1})

    def test_an_object_map_that_disagrees_with_the_table_is_caught(self) -> None:
        data = self.sound_image()
        volume = writer.Volume(data)
        block = volume.objects.root[0]
        numbers = bytearray(data[block * desktopfs.BLOCK_SIZE : (block + 1) * desktopfs.BLOCK_SIZE])
        numbers[0] &= ~(1 << desktopfs.OBJECT_ROOT)
        image = bytearray(data)
        mapped = self.rewritten(image, volume, volume.objects, bytes(numbers))

        def remapping(image: bytearray, at: int) -> None:
            image[at + desktopfs.CHECKPOINT_OBJECTS_OFFSET : at + desktopfs.CHECKPOINT_OBJECTS_OFFSET + 128] = mapped

        faults = writer.Volume(self.checkpointed(bytes(image), remapping)).check()
        self.assertTrue(any("object map has number 2 free" in fault for fault in faults), faults)

    def test_a_block_born_after_its_checkpoint_is_caught(self) -> None:
        # The object table is one block on a volume this small, so its root is its data block, and a later birth there
        # is in no node a check covers but the checkpoint's.
        def later(image: bytearray, at: int) -> None:
            birth = at + desktopfs.CHECKPOINT_TABLE_OFFSET + 72 + 8
            image[birth : birth + 6] = (7).to_bytes(6, "little")

        faults = writer.Volume(self.checkpointed(self.sound_image(), later)).check()
        self.assertTrue(any("born in generation 7, after the checkpoint" in fault for fault in faults), faults)

    def test_a_dead_list_naming_a_block_in_use_is_caught(self) -> None:
        # A dead list of one entry, in a block the free map is made to mark, naming a block of the live volume, which
        # forgetting a snapshot would then free under it. With no snapshot, nothing should be listed at all.
        data = self.sound_image()
        volume = writer.Volume(data)
        listed = volume.walk(volume.header(volume.entries(2)[1][1]))[0]
        holder = volume.blocks - desktopfs.ROOT_AREA_BLOCKS - 1

        list_block = bytearray(desktopfs.BLOCK_SIZE)
        desktopfs.FREED.pack_into(list_block, 0, listed, 1)

        recorded = bytearray(volume.read(volume.map).ljust(desktopfs.BLOCK_SIZE, b"\0"))
        recorded[holder // 8] |= 1 << (holder % 8)

        image = bytearray(data)
        image[holder * desktopfs.BLOCK_SIZE : (holder + 1) * desktopfs.BLOCK_SIZE] = list_block
        mapped = self.rewritten(image, volume, volume.map, bytes(recorded))
        dead = desktopfs.Header(
            kind=desktopfs.TYPE_FILE,
            size=desktopfs.FREED.size,
            root=(holder, desktopfs.check(bytes(list_block)), 1, 0),
        ).pack()

        def listing(image: bytearray, at: int) -> None:
            image[at + desktopfs.CHECKPOINT_MAP_OFFSET : at + desktopfs.CHECKPOINT_MAP_OFFSET + 128] = mapped
            image[at + self.USED : at + self.USED + 8] = (volume.blocks_used + 1).to_bytes(8, "little")
            image[at + desktopfs.CHECKPOINT_DEAD_OFFSET : at + desktopfs.CHECKPOINT_DEAD_OFFSET + 128] = dead

        faults = writer.Volume(self.checkpointed(bytes(image), listing)).check()
        self.assertTrue(any("is on a dead list and in use" in fault for fault in faults), faults)
        self.assertTrue(any("after the snapshot before it (0)" in fault for fault in faults), faults)


class UpdateTest(unittest.TestCase):
    """--update, run as the command line runs it, on a disk image with a master boot record."""

    OFFSET = 1024 * 1024
    SIZE = 4 * 1024 * 1024

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.addCleanup(self.directory.cleanup)
        self.image = self.root / "Data.img"
        self.source("zshrc", b"setopt")
        self.run_tool(
            "--output", str(self.image), "--label", "Data", "--uuid", "00000000-0000-0000-0000-000000000005",
            "--size", str(self.SIZE), "--partition-offset", str(self.OFFSET),
            "--entry", "/Home/.zshrc", str(self.root / "zshrc"),
            "--entry", "/Apps/Old/Old", str(self.root / "zshrc"),
        )  # fmt: skip

    def source(self, name: str, data: bytes) -> Path:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def run_tool(self, *arguments: str, expect: int = 0) -> None:
        tool = Path(__file__).with_name("mkdesktopfs.py")
        result = subprocess.run([sys.executable, str(tool), *arguments], capture_output=True, text=True)
        self.assertEqual(result.returncode, expect, result.stderr)

    def volume(self) -> writer.Volume:
        return writer.Volume(self.image.read_bytes()[self.OFFSET :])

    def modes(self, volume: writer.Volume, path: str) -> dict[str, int]:
        """The mode of each name in the directory at `path`."""
        number = desktopfs.OBJECT_ROOT
        for part in path.split("/")[1:]:
            number = {name: obj for name, obj, _, _ in volume.entries(number)}[part]
        return {name: volume.header(obj).mode for name, obj, _, _ in volume.entries(number)}

    def spoil(self, block: int) -> None:
        """Flips a byte of a block of the volume, as a bad sector would."""
        data = bytearray(self.image.read_bytes())
        data[self.OFFSET + block * desktopfs.BLOCK_SIZE + 100] ^= 0xFF
        self.image.write_bytes(bytes(data))

    def test_a_repair_puts_back_a_directory_both_copies_of_which_are_lost(self) -> None:
        # The root's one block and its copy spoiled: its objects, recorded as the root's, come back by number.
        volume = self.volume()
        root = volume.header(desktopfs.OBJECT_ROOT).root[0]
        numbers = {name: obj for name, obj, _, _ in volume.entries(desktopfs.OBJECT_ROOT)}
        self.spoil(root)
        self.spoil(desktopfs.partner_of(root, volume.mirror))
        self.run_tool("--update", str(self.image), expect=1)
        self.run_tool("--update", str(self.image), "--repair")

        volume = self.volume()
        self.assertEqual(volume.check(), [])
        self.assertEqual(
            sorted(name for name, _, _, _ in volume.entries(desktopfs.OBJECT_ROOT)),
            sorted(f"#{number}" for number in numbers.values()),
        )
        self.assertEqual(volume.file(f"/#{numbers['Home']}/.zshrc"), b"setopt")

    def test_a_repair_makes_damaged_file_data_zeros(self) -> None:
        volume = self.volume()
        number = {name: obj for name, obj, _, _ in volume.entries(desktopfs.OBJECT_ROOT)}["Home"]
        held = {name: obj for name, obj, _, _ in volume.entries(number)}[".zshrc"]
        self.spoil(volume.header(held).root[0])
        tool = Path(__file__).with_name("mkdesktopfs.py")
        result = subprocess.run(
            [sys.executable, str(tool), "--update", str(self.image), "--repair"], capture_output=True, text=True
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("/Home/.zshrc: bytes 0 to 4096 did not read", result.stderr)
        volume = self.volume()
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.file("/Home/.zshrc"), bytes(len(b"setopt")))

    def test_entries_join_what_the_volume_held(self) -> None:
        boot = self.image.read_bytes()[: self.OFFSET]
        program = self.source("bundle/Doom", b"program")
        program.chmod(0o755)
        self.source("bundle/Libraries/libdoom.so", b"library")
        self.source("wad", b"IWAD")

        self.run_tool(
            "--update", str(self.image),
            "--tree", "/Apps/Doom", str(self.root / "bundle"),
            "--entry", "/Home/Doom/doom1.wad", str(self.root / "wad"),
            "--entry", "/Home/.zshrc", str(program),
        )  # fmt: skip

        volume = self.volume()
        self.assertEqual(volume.check(), [])
        self.assertEqual((volume.label, volume.uuid.int), ("Data", 5))
        self.assertEqual(self.image.stat().st_size, self.OFFSET + self.SIZE)
        self.assertEqual(self.image.read_bytes()[: self.OFFSET], boot)
        self.assertEqual(volume.file("/Apps/Old/Old"), b"setopt")
        self.assertEqual(volume.file("/Apps/Doom/Doom"), b"program")
        self.assertEqual(volume.file("/Apps/Doom/Libraries/libdoom.so"), b"library")
        self.assertEqual(volume.file("/Home/Doom/doom1.wad"), b"IWAD")
        self.assertEqual(volume.file("/Home/.zshrc"), b"program", "an entry replaces a file at its path")

        self.assertEqual(self.modes(volume, "/Apps/Doom"), {"Doom": 0o755, "Libraries": 0o755})
        self.assertEqual(self.modes(volume, "/Apps/Doom/Libraries"), {"libdoom.so": 0o644})
        self.assertEqual(self.modes(volume, "/Home")[".zshrc"], 0o644, "--entry places a file, not a program")

    def test_an_update_dates_what_it_adds_and_nothing_else(self) -> None:
        def dates(path: str) -> tuple[int, int]:
            volume, number = self.volume(), desktopfs.OBJECT_ROOT
            for part in path.split("/")[1:]:
                number = {name: obj for name, obj, _, _ in volume.entries(number)}[part]
            return volume.header(number).modified, volume.header(number).created

        kept = dates("/Apps/Old/Old")
        started = time.time_ns() // 10**9 * 10**9
        self.run_tool("--update", str(self.image), "--entry", "/Apps/Old/New", str(self.source("new", b"new")))
        self.assertEqual(dates("/Apps/Old/Old"), kept)
        added = dates("/Apps/Old/New")
        self.assertGreaterEqual(min(added), started)

        self.run_tool("--update", str(self.image), "--entry", "/Other", str(self.source("other", b"other")))
        self.assertEqual(dates("/Apps/Old/New"), added)

    def test_a_date_file_dates_everything_in_a_new_image(self) -> None:
        sealed = self.root / "Dated.img"
        self.run_tool(
            "--output", str(sealed), "--seal", "--date-file", str(self.source("date", b"1700000000\n")),
            "--entry", "/Apps/Old/Old", str(self.root / "zshrc"), "--symlink", "/Apps/Link", "Old",
        )  # fmt: skip

        volume = writer.Volume(sealed.read_bytes())
        self.assertEqual(volume.check(), [])
        numbers = [desktopfs.OBJECT_ROOT]
        for number in numbers:
            header = volume.header(number)
            self.assertEqual((header.modified, header.created), (1700000000 * 10**9,) * 2)
            if header.kind == desktopfs.TYPE_DIRECTORY:
                numbers += [obj for _, obj, _, _ in volume.entries(number)]
        self.assertEqual(len(numbers), 5)

    def test_sharing_the_compression_changes_nothing(self) -> None:
        # Files of part of a chunk, of several batches and of exactly one, some of whose chunks do not compress.
        pieces = random.Random(3)
        words = b"".join(pieces.randbytes(40) * pieces.randint(1, 30) for _ in range(9000))
        noise = pieces.randbytes(3 * desktopfs.CHUNK_SIZE)
        large = self.source("large", words[: len(words) // 2] + noise + words[len(words) // 2 :])
        even = self.source("even", (words + noise)[-writer.BATCH_SIZE :])
        self.assertGreater(large.stat().st_size, max(writer.LEAST_SHARED, 2 * writer.BATCH_SIZE))
        options = [
            "--seal", "--compress", "--entry", "/Large", str(large), "--entry", "/Even", str(even),
            "--entry", "/Small", str(self.source("small", b"small" * 3000)),
            "--entry", "/Empty", str(self.source("empty", b"")),
        ]  # fmt: skip

        shared = self.root / "Shared.img"
        self.run_tool("--output", str(shared), *options)
        alone = self.root / "Alone.img"
        with (
            mock.patch.object(writer, "LEAST_SHARED", sys.maxsize),
            mock.patch.object(sys, "argv", ["mkdesktopfs.py", "--output", str(alone), *options]),
        ):
            self.assertEqual(writer.main(), 0)
        self.assertTrue(shared.read_bytes() == alone.read_bytes(), "the images differ")

        volume = writer.Volume(shared.read_bytes())
        self.assertEqual(volume.check(), [])
        self.assertTrue(volume.file("/Large") == large.read_bytes(), "/Large does not read back")

    def test_a_sealed_disk_is_as_large_as_its_volume(self) -> None:
        sealed = self.root / "Desktop.img"
        self.run_tool(
            "--output", str(sealed), "--seal", "--partition-offset", str(self.OFFSET),
            "--entry", "/Apps/Old/Old", str(self.root / "zshrc"),
        )  # fmt: skip

        volume = writer.Volume(sealed.read_bytes()[self.OFFSET :])
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.blocks_used, volume.blocks)
        self.assertEqual(sealed.stat().st_size, self.OFFSET + volume.blocks * desktopfs.BLOCK_SIZE)
        sectors = int.from_bytes(sealed.read_bytes()[446 + 12 : 446 + 16], "little")
        self.assertEqual(sectors * 512, volume.blocks * desktopfs.BLOCK_SIZE)

    def test_removal_leaves_nothing_of_the_old_copy(self) -> None:
        self.source("bundle/Doom", b"new")
        self.run_tool(
            "--update", str(self.image),
            "--remove", "/apps/old", "--remove", "/Apps/Missing/Thing",
            "--tree", "/Apps/Old", str(self.root / "bundle"),
        )  # fmt: skip
        volume = self.volume()
        self.assertEqual(volume.check(), [])
        self.assertEqual(sorted(self.modes(volume, "/Apps/Old")), ["Doom"])
        self.assertEqual(volume.file("/Home/.zshrc"), b"setopt")

    def test_grow_enlarges_the_volume_and_its_partition(self) -> None:
        large = self.source("large", bytes(range(256)) * (24 * 1024))
        self.run_tool("--update", str(self.image), "--entry", "/Home/large", str(large), expect=1)

        self.run_tool("--update", str(self.image), "--grow", "--entry", "/Home/large", str(large))
        volume = self.volume()
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.file("/Home/large"), large.read_bytes())
        self.assertEqual(volume.file("/Home/.zshrc"), b"setopt")
        size = volume.blocks * desktopfs.BLOCK_SIZE
        self.assertEqual(size % writer.GROWTH, 0)
        self.assertEqual(self.image.stat().st_size, self.OFFSET + size)
        sectors = int.from_bytes(self.image.read_bytes()[446 + 12 : 446 + 16], "little")
        self.assertEqual(sectors * 512, size)

        # A volume with room is left its size.
        self.run_tool("--update", str(self.image), "--grow", "--entry", "/Home/small", str(self.root / "zshrc"))
        self.assertEqual(self.volume().blocks * desktopfs.BLOCK_SIZE, size)

        # Unless it has less free than asked for.
        self.run_tool("--update", str(self.image), "--grow", "--free", str(size))
        volume = self.volume()
        self.assertEqual(volume.check(), [])
        self.assertGreaterEqual((volume.blocks - volume.blocks_used) * desktopfs.BLOCK_SIZE, size)
        self.assertEqual(volume.file("/Home/large"), large.read_bytes())

    def test_grow_makes_room_for_runs_between_mirrored_metadata(self) -> None:
        # As many blocks as the volume has would hold both files, but not in the runs they are laid out in, between the
        # copies of the volume's metadata.
        first = self.source("first", bytes(range(256)) * (1300 * 4))
        second = self.source("second", bytes(range(255, -1, -1)) * (1300 * 4))
        self.run_tool(
            "--update", str(self.image), "--grow",
            "--entry", "/Home/first", str(first), "--entry", "/Home/second", str(second),
        )  # fmt: skip
        volume = self.volume()
        self.assertEqual(volume.check(), [])
        self.assertEqual(volume.file("/Home/first"), first.read_bytes())
        self.assertEqual(volume.file("/Home/second"), second.read_bytes())
        self.assertEqual(volume.blocks * desktopfs.BLOCK_SIZE, writer.GROWTH)

    def test_an_images_length_costs_nothing_to_read(self) -> None:
        # A terabyte of hole after the volume, which reading the image whole would not survive.
        os.truncate(self.image, 1 << 40)
        self.run_tool("--check", str(self.image))
        self.run_tool("--update", str(self.image), "--entry", "/Home/added", str(self.root / "zshrc"))
        self.assertEqual(self.image.stat().st_size, self.OFFSET + self.SIZE)
        self.assertEqual(self.volume().check(), [])
        self.assertEqual(self.volume().file("/Home/added"), b"setopt")

    def test_a_volume_is_found_where_it_is_said_to_be(self) -> None:
        elsewhere = self.root / "elsewhere.img"
        elsewhere.write_bytes(bytes(3 * desktopfs.BLOCK_SIZE) + self.image.read_bytes()[self.OFFSET :])
        self.run_tool("--check", str(elsewhere), "--offset", str(3 * desktopfs.BLOCK_SIZE))
        self.run_tool("--check", str(elsewhere), expect=1)

    def test_a_directory_is_not_replaced_by_a_file(self) -> None:
        self.run_tool("--update", str(self.image), "--entry", "/Home", str(self.root / "zshrc"), expect=1)
        self.assertEqual(self.volume().file("/Home/.zshrc"), b"setopt")


@unittest.skipUnless(load("crypto.py").available(), "OpenSSL's libcrypto is not on this machine")
class EncryptTest(unittest.TestCase):
    """--encrypt, and reading, checking and updating an encrypted volume, run as the command line runs them."""

    SIZE = 4 * 1024 * 1024

    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.addCleanup(self.directory.cleanup)
        self.image = self.root / "Secret.img"
        self.password = self.root / "password"
        self.password.write_text("correct horse\n")
        (self.root / "note").write_bytes(b"in the clear only here")
        printed = self.run_tool(
            "--output", str(self.image), "--size", str(self.SIZE), "--encrypt", "--password-file",
            str(self.password), "--entry", "/Note.txt", str(self.root / "note"),
        )  # fmt: skip
        self.recovery = self.root / "recovery"
        self.recovery.write_text(printed.removeprefix("recovery key: ").strip() + "\n")

    def run_tool(self, *arguments: str, expect: int = 0) -> str:
        tool = Path(__file__).with_name("mkdesktopfs.py")
        result = subprocess.run([sys.executable, str(tool), *arguments], capture_output=True, text=True)
        self.assertEqual(result.returncode, expect, result.stderr)
        return result.stdout

    def read(self, *unlock: str) -> str:
        return self.run_tool("--read", str(self.image), "/Note.txt", *unlock)

    def test_nothing_is_in_the_clear(self) -> None:
        self.assertNotIn(b"in the clear only here", self.image.read_bytes())

    def test_the_password_and_the_recovery_key_both_unlock_it(self) -> None:
        self.assertEqual(self.read("--password-file", str(self.password)), "in the clear only here")
        self.assertEqual(self.read("--recovery-file", str(self.recovery)), "in the clear only here")
        checked = self.run_tool("--check", str(self.image), "--password-file", str(self.password))
        self.assertIn("encrypted, sound", checked)

    def test_a_wrong_password_and_none_are_refused(self) -> None:
        wrong = self.root / "wrong"
        wrong.write_text("incorrect horse\n")
        self.run_tool("--read", str(self.image), "/Note.txt", "--password-file", str(wrong), expect=1)
        self.run_tool("--read", str(self.image), "/Note.txt", expect=1)

    def test_one_damaged_copy_of_the_key_area_is_survived(self) -> None:
        with open(self.image, "r+b") as handle:
            handle.seek(desktopfs.KEY_AREA_FIRST * desktopfs.BLOCK_SIZE + 100)
            handle.write(b"damage")
        self.assertEqual(self.read("--password-file", str(self.password)), "in the clear only here")

    def test_an_update_keeps_the_key_and_its_slots(self) -> None:
        (self.root / "more").write_bytes(b"added later")
        self.run_tool(
            "--update", str(self.image), "--password-file", str(self.password),
            "--entry", "/More.txt", str(self.root / "more"),
        )  # fmt: skip
        self.assertEqual(self.read("--recovery-file", str(self.recovery)), "in the clear only here")
        more = self.run_tool("--read", str(self.image), "/More.txt", "--password-file", str(self.password))
        self.assertEqual(more, "added later")
        self.assertNotIn(b"added later", self.image.read_bytes())

    def test_an_update_encrypts_a_volume_in_the_clear(self) -> None:
        clear = self.root / "Clear.img"
        self.run_tool(
            "--output", str(clear), "--size", str(self.SIZE), "--entry", "/Note.txt", str(self.root / "note"),
        )  # fmt: skip
        printed = self.run_tool("--update", str(clear), "--encrypt", "--password-file", str(self.password))
        self.assertTrue(printed.startswith("recovery key: "))
        self.assertNotIn(b"in the clear only here", clear.read_bytes())
        read = self.run_tool("--read", str(clear), "/Note.txt", "--password-file", str(self.password))
        self.assertEqual(read, "in the clear only here")

    def test_a_sealed_volume_is_not_encrypted(self) -> None:
        self.run_tool(
            "--output", str(self.root / "Sealed.img"), "--seal", "--encrypt", "--password-file", str(self.password),
            expect=1,
        )  # fmt: skip


if __name__ == "__main__":
    unittest.main()
