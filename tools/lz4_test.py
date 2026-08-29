#!/usr/bin/env python3
"""Tests for the LZ4 compressor and the chunked stream the volume writer stores.

The compressor here and the decompressor in services/filesystem/desktopfs.cpp are two
implementations of one format, and nothing about a volume can catch them disagreeing: a chunk that
expands wrongly is a file that reads wrongly, with every checksum and the seal intact. What catches
that is the running system reading a compressed install byte for byte. What is here is the half that
can be checked on the build machine -- that what this produces is what the format says, and that the
round trip holds for the shapes a compressor gets wrong.
"""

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
        # looking for one -- the last five bytes are literals and no match may end within twelve.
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


class StreamTest(unittest.TestCase):
    """The table at the front of a compressed object, which is what the reader walks."""

    def test_the_table_says_what_the_chunks_are(self) -> None:
        data = b"a boring and highly repetitive payload " * 6000
        stream = writer.compressed_stream(data)
        self.assertIsNotNone(stream)

        count = desktopfs.CHUNK_COUNT.unpack_from(stream, 0)[0]
        expected = (len(data) + desktopfs.CHUNK_SIZE - 1) // desktopfs.CHUNK_SIZE
        self.assertEqual(count, expected)

        lengths = [desktopfs.CHUNK_LENGTH.unpack_from(stream, 4 + index * 4)[0] for index in range(count)]

        # The chunks follow the table, padded to eight, back to back and in order.
        at = (4 + count * 4 + 7) & ~7
        rebuilt = b""
        for index, length in enumerate(lengths):
            covers = min(desktopfs.CHUNK_SIZE, len(data) - index * desktopfs.CHUNK_SIZE)
            rebuilt += lz4.decompress(stream[at : at + length], covers)
            at += length

        self.assertEqual(rebuilt, data)
        self.assertEqual(at, len(stream))

    def test_something_that_does_not_shrink_is_left_alone(self) -> None:
        # A compressor that stored noise anyway would cost a decompression per read to save nothing.
        random.seed(9)
        self.assertIsNone(writer.compressed_stream(random.randbytes(200000)))


if __name__ == "__main__":
    unittest.main()
