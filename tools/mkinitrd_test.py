#!/usr/bin/env python3
"""Tests for the ramdisk an ARM boot loader passes the kernel."""

from __future__ import annotations

import struct
import unittest

import mkinitrd


class InitrdTest(unittest.TestCase):
    def test_every_part_starts_on_a_page(self) -> None:
        archive = b"A" * 5000
        disks = [b"1" * 512, b"2" * 8192]
        built = mkinitrd.initrd(archive, disks)

        self.assertEqual(len(built), (2 + 1 + 1 + 2) * mkinitrd.PAGE)
        self.assertEqual(built[: len(archive)], archive)
        self.assertEqual(built[8192 : 8192 + 8], b"DTOPDISK")
        self.assertEqual(struct.unpack_from("<4Q", built, 8192 + 8), (512, 8192, 0, 0))
        self.assertEqual(built[12288 : 12288 + 512], disks[0])
        self.assertEqual(built[16384:], disks[1])

    def test_only_disks_the_kernel_takes(self) -> None:
        for disks in ([b"x" * 512] * 5, [b"x" * 513], [b""]):
            with self.subTest(sizes=[len(disk) for disk in disks]), self.assertRaises(ValueError):
                mkinitrd.initrd(b"A", disks)


if __name__ == "__main__":
    unittest.main()
