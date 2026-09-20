#!/usr/bin/env python3
"""Tests for the boot archive writer's format and path rules."""

from __future__ import annotations

import importlib.util
import io
import struct
import tempfile
import unittest
from contextlib import redirect_stderr
from pathlib import Path


def load_writer():
    path = Path(__file__).with_name("mkbootarchive.py")
    spec = importlib.util.spec_from_file_location("mkbootarchive", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


writer = load_writer()


class BootArchiveWriterTest(unittest.TestCase):
    def test_canonical_paths(self) -> None:
        self.assertIsNone(writer.path_error("/Desktop/Apps/Test"))

        invalid = (
            "Desktop/Apps/Test",
            "/",
            "/Desktop/Apps/",
            "/Desktop//Test",
            "/Desktop/./Test",
            "/Desktop/../Test",
            "/Desktop/Apps/Tést",
            "/" + "x" * writer.NAME_SIZE,
        )
        for path in invalid:
            with self.subTest(path=path):
                self.assertIsNotNone(writer.path_error(path))

    def test_layout_is_aligned_terminated_and_reproducible(self) -> None:
        entries = [
            ("/Desktop/Apps/Test", b"\x7fELF"),
            ("/Desktop/Manifests/Packages/test.json", b"{}"),
        ]
        archive = writer.build(entries, 4096)
        self.assertEqual(archive, writer.build(entries, 4096))

        header = struct.unpack_from(writer.HEADER_FORMAT, archive)
        self.assertEqual(header[0], writer.MAGIC)
        self.assertEqual(header[1], 2)
        self.assertEqual(header[4], len(entries))
        self.assertEqual(header[5], 4096)
        self.assertEqual(header[7], len(archive))

        for index, (path, data) in enumerate(entries):
            raw_path, offset, size = struct.unpack_from(
                writer.ENTRY_FORMAT, archive, writer.HEADER_SIZE + index * writer.ENTRY_SIZE
            )
            self.assertEqual(raw_path.split(b"\0", 1)[0].decode("ascii"), path)
            self.assertEqual(offset % 4096, 0)
            self.assertEqual(size, len(data))
            self.assertEqual(archive[offset : offset + size], data)
            self.assertEqual(archive[offset + size], 0)

    def test_duplicate_paths_are_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "file"
            source.write_bytes(b"contents")
            pairs = [["/Desktop/Apps/Test", str(source)]] * 2

            with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                writer.read_entries(pairs)


if __name__ == "__main__":
    unittest.main()
