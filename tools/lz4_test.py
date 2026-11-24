#!/usr/bin/env python3
"""Test LZ4 block compression and desktopfs chunk streams, including boundary cases
and round trips. Running-system tests also read compressed install files."""

from __future__ import annotations

import importlib.util
import os
import random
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


lz4 = load("lz4.py")
desktopfs = load("desktopfs.py")
writer = load("mkdesktopfs.py")


class RoundTripTest(unittest.TestCase):
    def check(self, data: bytes) -> bytes:
        packed = lz4.compress(data)
        self.assertEqual(lz4.decompress(packed, len(data)), data)
        return packed

    def test_the_shapes_a_compressor_gets_wrong(self) -> None:
        # Empty, shorter than a match, exactly a match, and the boundary where the format stops
        # looking for one: the last five bytes are literals and no match may end within twelve.
        for length in [0, 1, 3, 4, 5, 11, 12, 13, 16, 17]:
            self.check(b"x" * length)
            self.check(bytes(range(length)))

    def test_a_run_of_one_byte_is_an_overlapping_match(self) -> None:
        # The case a decompressor cannot answer with a plain copy: the match overlaps what it is
        # being copied into, which is how a long run is expressed at all.
        packed = self.check(b"q" * 10000)
        self.assertLess(len(packed), 100)

    def test_repetition_compresses_and_noise_does_not(self) -> None:
        text = b"the quick brown fox jumps over the lazy dog " * 200
        self.assertLess(len(self.check(text)), len(text) // 8)

        random.seed(3)
        noise = random.randbytes(20000)
        self.assertGreaterEqual(len(self.check(noise)), len(noise))

    def test_matches_at_the_greatest_distance(self) -> None:
        # Just inside and just outside the sixteen-bit offset a match is expressed with.
        for gap in (65000, 65534, 65535, 65540, 70000):
            self.check(b"abcdefgh" + os.urandom(gap) + b"abcdefgh" + bytes(32))

    def test_a_long_input_round_trips(self) -> None:
        random.seed(5)
        pieces = [random.randbytes(50) * random.randint(1, 40) for _ in range(400)]
        self.check(b"".join(pieces))


class ChunkTest(unittest.TestCase):
    """A compressed chunk as the writer stores it, which is what the reader decompresses."""

    def test_each_chunk_says_how_long_its_block_is(self) -> None:
        data = b"a boring and highly repetitive payload " * 6000
        chunks = writer.compress_chunks(data)
        self.assertEqual(len(chunks), (len(data) + desktopfs.CHUNK_SIZE - 1) // desktopfs.CHUNK_SIZE)

        rebuilt = b""
        for index, stored in enumerate(chunks):
            self.assertIsNotNone(stored)
            self.assertEqual(len(stored) % desktopfs.BLOCK_SIZE, 0)
            (length,) = desktopfs.CHUNK_LENGTH.unpack_from(stored, 0)
            covers = min(desktopfs.CHUNK_SIZE, len(data) - index * desktopfs.CHUNK_SIZE)
            rebuilt += lz4.decompress(stored[4 : 4 + length], covers)

        self.assertEqual(rebuilt, data)

    def test_a_chunk_that_saves_no_block_is_left_alone(self) -> None:
        # Stored compressed, it would cost a decompression per read to save nothing: noise, and a chunk of one block,
        # which compressing cannot make smaller.
        random.seed(9)
        self.assertEqual(writer.compress_chunks(random.randbytes(200000)), [None] * 4)
        self.assertEqual(writer.compress_chunks(b"z" * 100), [None])


if __name__ == "__main__":
    unittest.main()
