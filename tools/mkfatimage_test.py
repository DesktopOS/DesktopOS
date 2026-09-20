#!/usr/bin/env python3
"""Test the image writer's partition tables, sector arithmetic and accepted paths.
Filesystem construction is delegated to mtools."""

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
