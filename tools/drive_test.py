#!/usr/bin/env python3
"""Test the parts of tools/drive.py that need no machine: its PNG files, comparing screens, and reading steps."""

from __future__ import annotations

import importlib.util
import os
import struct
import tempfile
import unittest
import zlib
from pathlib import Path


def load_drive():
    path = Path(__file__).with_name("drive.py")
    spec = importlib.util.spec_from_file_location("drive", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


drive = load_drive()


def pixels(width: int, height: int) -> bytes:
    """A pattern with no two neighboring channels alike, so a filter applied wrongly shows."""
    return bytes(
        (x * 7 + y * 13 + channel * 101) & 0xFF for y in range(height) for x in range(width) for channel in range(3)
    )


class PngTest(unittest.TestCase):
    def setUp(self) -> None:
        self.directory = tempfile.TemporaryDirectory()
        self.path = os.path.join(self.directory.name, "image.png")

    def tearDown(self) -> None:
        self.directory.cleanup()

    def test_round_trip(self) -> None:
        rgb = pixels(5, 4)
        drive.write_png(self.path, 5, 4, rgb)
        self.assertEqual(drive.read_png(self.path), (5, 4, rgb))

    def test_reads_every_filter_and_alpha(self) -> None:
        # One row per filter type, each encoded as an image editor would, over RGBA.
        width, height, channels = 3, 5, 4
        rgba = bytes(
            (x * 31 + y * 17 + channel * 59) & 0xFF
            for y in range(height)
            for x in range(width)
            for channel in range(channels)
        )
        stride = width * channels
        rows = [rgba[y * stride : (y + 1) * stride] for y in range(height)]
        encoded = b""
        for kind, row in enumerate(rows):
            previous = rows[kind - 1] if kind else bytes(stride)
            line = bytearray()
            for i in range(stride):
                left = row[i - channels] if i >= channels else 0
                up = previous[i]
                corner = previous[i - channels] if i >= channels else 0
                guess = left + up - corner
                a, b, c = abs(guess - left), abs(guess - up), abs(guess - corner)
                predicted = [0, left, up, (left + up) // 2, left if a <= b and a <= c else up if b <= c else corner][
                    kind
                ]
                line.append((row[i] - predicted) & 0xFF)
            encoded += bytes([kind]) + bytes(line)

        def chunk(kind: bytes, body: bytes) -> bytes:
            return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))

        with open(self.path, "wb") as into:
            into.write(b"\x89PNG\r\n\x1a\n")
            into.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)))
            into.write(chunk(b"IDAT", zlib.compress(encoded)))
            into.write(chunk(b"IEND", b""))

        rgb = b"".join(rgba[i : i + 3] for i in range(0, len(rgba), 4))
        self.assertEqual(drive.read_png(self.path), (width, height, rgb))

    def test_reads_what_qemu_writes(self) -> None:
        path = os.path.join(self.directory.name, "screen.ppm")
        rgb = pixels(4, 2)
        with open(path, "wb") as into:
            into.write(b"P6\n4 2\n255\n" + rgb)
        self.assertEqual(drive.read_ppm(path), (4, 2, rgb))


class DifferencesTest(unittest.TestCase):
    def test_finds_changed_pixels_outside_ignored_rectangles(self) -> None:
        expected = bytearray(pixels(6, 4))
        actual = bytearray(expected)
        for x, y in ((1, 1), (4, 2), (5, 3)):
            actual[(y * 6 + x) * 3] ^= 0x80
        self.assertEqual(drive.differences(6, 4, bytes(expected), bytes(actual), []), [(1, 1), (4, 2), (5, 3)])
        self.assertEqual(drive.differences(6, 4, bytes(expected), bytes(actual), [(4, 2, 2, 2)]), [(1, 1)])

    def test_tolerates_one_level(self) -> None:
        expected = bytes([100, 100, 100])
        self.assertEqual(drive.differences(1, 1, expected, bytes([101, 99, 100]), []), [])
        self.assertEqual(drive.differences(1, 1, expected, bytes([102, 100, 100]), []), [(0, 0)])


class StepsTest(unittest.TestCase):
    def test_one_action_and_its_own_options(self) -> None:
        self.assertEqual(drive.action_of({"click": [1, 2], "button": "right"}), "click")
        with self.assertRaises(drive.StepError):
            drive.action_of({"click": [1, 2], "type": "a"})
        with self.assertRaises(drive.StepError):
            drive.action_of({"type": "a", "timeout": 3})
        with self.assertRaises(drive.StepError):
            drive.action_of({"hover": [1, 2]})

    def test_a_button_can_be_held(self) -> None:
        self.assertEqual(drive.action_of({"press": [1, 2], "button": "right"}), "press")
        self.assertEqual(drive.action_of({"release": [3, 4]}), "release")
        with self.assertRaises(drive.StepError):
            drive.action_of({"press": [1, 2], "count": 2})
        with self.assertRaises(drive.StepError):
            drive.button_of({"button": "fourth"})

    def test_the_wheel_takes_notches(self) -> None:
        self.assertEqual(drive.action_of({"wheel": [1, 2], "notches": -3}), "wheel")
        with self.assertRaises(drive.StepError):
            drive.action_of({"wheel": [1, 2], "count": 2})

    def test_a_key_can_be_held(self) -> None:
        self.assertEqual(drive.action_of({"key": "meta", "hold": 2}), "key")
        with self.assertRaises(drive.StepError):
            drive.action_of({"type": "a", "hold": 2})

    def test_key_names(self) -> None:
        self.assertEqual(drive.key_codes("meta-spc"), ["meta_l", "spc"])
        self.assertEqual(drive.key_codes("ctrl-shift-t"), ["ctrl", "shift", "t"])
        self.assertEqual(drive.key_codes("Enter"), ["ret"])
        self.assertEqual(drive.key_codes("ctrl-/"), ["ctrl", "slash"])
        self.assertEqual(drive.key_codes("-"), ["minus"])
        with self.assertRaises(drive.StepError):
            drive.key_codes("ctrl-A")

    def test_size_replaces_the_build_s(self) -> None:
        command = ["qemu", "-device", "virtio-gpu-device,xres=2560,yres=1920", "-m", "2048"]
        self.assertEqual(drive.configured_size(command), (2560, 1920))
        self.assertEqual(drive.set_size(command, "1280x800"), (1280, 800))
        self.assertEqual(command[2], "virtio-gpu-device,xres=1280,yres=800")

    def test_outputs_name_the_gpu_once(self) -> None:
        command = ["qemu", "-device", "virtio-gpu-pci,xres=1280,yres=800", "-m", "2048"]
        drive.run.set_outputs(command, 2)
        self.assertEqual(command[2], "virtio-gpu-pci,xres=1280,yres=800,id=video0,max_outputs=2")
        drive.run.set_outputs(command, 3)
        self.assertEqual(command[2], "virtio-gpu-pci,xres=1280,yres=800,id=video0,max_outputs=3")
        with self.assertRaises(SystemExit):
            drive.run.set_outputs(command, 17)


if __name__ == "__main__":
    unittest.main()
