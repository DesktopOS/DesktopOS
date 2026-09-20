#!/usr/bin/env python3
"""Test which disks tools/deploy.py will write to, and where it writes on one.

The writing itself needs a disk, which a test cannot exercise. What is testable is the part that
decides: everything that says no, the layout that says where, which partition a refresh goes
through, and what one file lands as once the volume is mounted."""

from __future__ import annotations

import contextlib
import importlib.util
import io
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


def load_deploy():
    path = Path(__file__).with_name("deploy.py")
    spec = importlib.util.spec_from_file_location("deploy", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


deploy = load_deploy()

PARTITIONS = [
    {"label": "BOOT", "kind": "esp", "offset": 1048576, "size": 50331648},
    {"label": "DESKTOPOS", "kind": "desktopfs", "offset": 51380224, "size": 67108864},
    {"label": "Data", "kind": "desktopfs", "offset": 118489088, "size": 67108864},
]


def stick(**overrides) -> dict:
    """What diskutil says about a USB stick, which is the one thing that may be written."""
    info = {
        "DeviceIdentifier": "disk4",
        "Internal": False,
        "Ejectable": True,
        "RemovableMediaOrExternalDevice": True,
        "BusProtocol": "USB",
        "WholeDisk": True,
        "TotalSize": 32_000_000_000,
        "MediaName": "Some Stick",
    }
    info.update(overrides)
    return info


class RefusalTest(unittest.TestCase):
    def test_a_usb_stick_is_allowed(self) -> None:
        self.assertIsNone(deploy.refusal(stick()))

    def test_an_internal_disk_is_refused(self) -> None:
        self.assertIn("internal", deploy.refusal(stick(Internal=True)))

    def test_a_fixed_disk_is_refused(self) -> None:
        why = deploy.refusal(stick(Ejectable=False, RemovableMediaOrExternalDevice=False))
        self.assertIn("removable", why)

    def test_an_internal_bus_is_refused(self) -> None:
        for bus in ("PCI-Express", "SATA", "Apple Fabric"):
            self.assertIn(bus, deploy.refusal(stick(BusProtocol=bus)))

    def test_the_running_system_is_refused(self) -> None:
        for mount in deploy.SYSTEM_MOUNTS:
            self.assertIn("running system", deploy.refusal(stick(MountPoint=mount)))

    def test_a_partition_is_refused(self) -> None:
        self.assertIn("partition", deploy.refusal(stick(WholeDisk=False)))

    def test_an_external_usb_disk_with_a_data_mount_is_allowed(self) -> None:
        # Mounted, but not as anything the running system is served from.
        self.assertIsNone(deploy.refusal(stick(MountPoint="/Volumes/BOOT")))


class LayoutTest(unittest.TestCase):
    def test_the_esp_is_found_by_kind(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            with open(Path(directory) / deploy.LAYOUT, "w", encoding="utf-8") as into:
                json.dump({"partitions": PARTITIONS}, into)

            self.assertEqual(deploy.partition(directory, "esp")["label"], "BOOT")

    def test_the_system_volume_is_found_by_label(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            with open(Path(directory) / deploy.LAYOUT, "w", encoding="utf-8") as into:
                json.dump({"partitions": PARTITIONS}, into)

            entry = deploy.partition(directory, "desktopfs", "DESKTOPOS")
            self.assertEqual(entry["offset"], 51380224)

            # And not the other desktopfs volume, which a refresh must leave alone.
            self.assertNotEqual(entry["offset"], 118489088)

    def test_a_missing_layout_is_an_error_rather_than_a_guess(self) -> None:
        with tempfile.TemporaryDirectory() as directory, self.assertRaises(SystemExit):
            deploy.partition(directory, "esp")

    def test_a_partition_that_is_not_there_is_an_error(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            with open(Path(directory) / deploy.LAYOUT, "w", encoding="utf-8") as into:
                json.dump({"partitions": PARTITIONS}, into)

            with self.assertRaises(SystemExit):
                deploy.partition(directory, "desktopfs", "Nothing")


class ArgumentTest(unittest.TestCase):
    """Which build gets written, which is the one thing here that must never be inferred."""

    def run_deploy(self, *arguments: str) -> tuple[int, str]:
        result = subprocess.run(
            [sys.executable, str(Path(__file__).with_name("deploy.py")), *arguments],
            capture_output=True,
            check=False,
        )
        return result.returncode, (result.stdout + result.stderr).decode(errors="replace")

    def test_writing_without_naming_a_build_is_refused(self) -> None:
        code, output = self.run_deploy("write", "--disk", "/dev/disk99", "--no-build")
        self.assertNotEqual(code, 0)
        self.assertIn("say which build", output)

    def test_a_word_that_is_not_a_build_is_refused(self) -> None:
        """It used to be accepted and ignored, so `write test` wrote the production image."""
        code, output = self.run_deploy("write", "test", "x86_64", "extra", "--disk", "/dev/disk99")
        self.assertNotEqual(code, 0)
        self.assertIn("unrecognized", output)

    def test_listing_needs_no_build(self) -> None:
        _code, output = self.run_deploy("list")
        self.assertNotIn("say which build", output)

    def test_each_build_resolves_to_its_own_directory(self) -> None:
        self.assertTrue(deploy.build_directory("test", "x86_64").endswith("build-x86_64"))
        self.assertTrue(deploy.build_directory("production", "x86_64").endswith("build-x86_64-production"))

    def test_the_other_architecture_is_refused(self) -> None:
        code, output = self.run_deploy("write", "test", "aarch64", "--disk", "/dev/disk99", "--no-build")
        self.assertNotEqual(code, 0)
        self.assertIn("PC boot medium", output)

    def test_a_saved_image_is_only_accepted_for_write_or_update(self) -> None:
        code, output = self.run_deploy(
            "system", "test", "x86_64", "--disk", "/dev/disk99", "--image", "/tmp/Desktop.usb"
        )
        self.assertNotEqual(code, 0)
        self.assertIn("--image is only supported with write or update", output)

    def test_a_saved_image_is_written_without_rebuilding(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "Desktop.usb"
            with image.open("wb") as into:
                into.truncate(1024 * 1024)

            arguments = ["deploy.py", "write", "test", "x86_64", "--disk", "/dev/disk4", "--image", str(image)]
            with (
                mock.patch.object(deploy.sys, "argv", arguments),
                mock.patch.object(deploy.sys, "platform", "darwin"),
                mock.patch.object(deploy, "prepare") as prepare,
                mock.patch.object(deploy, "chosen", return_value=stick()),
                mock.patch.object(deploy, "confirm"),
                mock.patch.object(deploy, "quiesce"),
                mock.patch.object(deploy, "copy_region") as copy_region,
                mock.patch.object(deploy.subprocess, "run"),
            ):
                self.assertEqual(deploy.main(), 0)

            prepare.assert_not_called()
            copy_region.assert_called_once_with(str(image), 0, "/dev/rdisk4", 0, 1024 * 1024)

    def test_a_saved_image_updates_boot_files_and_arguments_without_rebuilding(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "Desktop.usb"
            image.touch()
            source_paths = [path for path, _source in deploy.ESP_FILES] + [deploy.COMMAND_LINE_PATH]
            contents = {path: path.encode() for path in source_paths}
            arguments = ["deploy.py", "update", "test", "x86_64", "--disk", "/dev/disk4", "--image", str(image)]
            with (
                mock.patch.object(deploy.sys, "argv", arguments),
                mock.patch.object(deploy.sys, "platform", "darwin"),
                mock.patch.object(deploy, "prepare") as prepare,
                mock.patch.object(deploy, "chosen", return_value=stick()),
                mock.patch.object(
                    deploy, "image_esp_file", side_effect=lambda _image, path: contents[path]
                ) as read_file,
                mock.patch.object(deploy, "esp", return_value=contextlib.nullcontext(directory)),
                mock.patch.object(deploy, "put") as put,
                mock.patch.object(deploy.subprocess, "run"),
            ):
                self.assertEqual(deploy.main(), 0)

            prepare.assert_not_called()
            self.assertEqual(read_file.call_args_list, [mock.call(str(image), path) for path in source_paths])
            self.assertEqual(put.call_args_list, [mock.call(directory, path, contents[path]) for path in source_paths])


class EspFilesTest(unittest.TestCase):
    def test_the_loader_and_the_kernel_travel_together(self) -> None:
        """They share BootInfo, so a stick carrying one of each from different builds will not boot."""
        paths = [image for image, _ in deploy.ESP_FILES]
        self.assertIn("EFI/BOOT/BOOTX64.EFI", paths)
        self.assertIn("Desktop/System/Kernel", paths)
        self.assertIn("Desktop/System/Boot.img", paths)

    def test_the_paths_are_within_the_volume(self) -> None:
        """They are joined onto a mount point, so a leading separator would escape it."""
        for path in [image for image, _ in deploy.ESP_FILES] + [deploy.COMMAND_LINE_PATH, deploy.BOOT_LOG_PATH]:
            self.assertFalse(path.startswith("/"), path)


class EspDeviceTest(unittest.TestCase):
    """Which partition a refresh is written through, which is the one macOS calls EFI."""

    def diskutil(self, *partitions: dict):
        listing = {"AllDisksAndPartitions": [{"DeviceIdentifier": "disk4", "Partitions": list(partitions)}]}
        return lambda *arguments: listing

    def test_the_efi_partition_is_found_among_the_volumes(self) -> None:
        deploy.diskutil = self.diskutil(
            {"DeviceIdentifier": "disk4s1", "Content": "EFI"},
            {"DeviceIdentifier": "disk4s2", "Content": "Microsoft Basic Data"},
            {"DeviceIdentifier": "disk4s3", "Content": "Microsoft Basic Data"},
        )
        self.assertEqual(deploy.esp_device("disk4"), "disk4s1")

    def test_a_disk_holding_no_efi_partition_is_refused(self) -> None:
        deploy.diskutil = self.diskutil({"DeviceIdentifier": "disk4s1", "Content": "Apple_HFS"})
        with self.assertRaises(SystemExit):
            deploy.esp_device("disk4")

    def test_a_disk_holding_two_is_refused_rather_than_guessed_at(self) -> None:
        deploy.diskutil = self.diskutil(
            {"DeviceIdentifier": "disk4s1", "Content": "EFI"},
            {"DeviceIdentifier": "disk4s2", "Content": "EFI"},
        )
        with self.assertRaises(SystemExit):
            deploy.esp_device("disk4")

    def tearDown(self) -> None:
        deploy.diskutil = self.original

    def setUp(self) -> None:
        self.original = deploy.diskutil


class ElevatedTest(unittest.TestCase):
    """Mounting an EFI system partition is root's to do on a disk but not on a disk image."""

    def setUp(self) -> None:
        self.original = deploy.subprocess.run
        self.commands: list[list[str]] = []
        # The notice that a password is about to be asked for is not this suite's to print.
        quiet = contextlib.redirect_stdout(io.StringIO())
        quiet.__enter__()
        self.addCleanup(quiet.__exit__, None, None, None)

    def tearDown(self) -> None:
        deploy.subprocess.run = self.original

    def answer(self, *codes: tuple[int, bytes]):
        replies = list(codes)

        def run(command, **_kwargs):
            self.commands.append(command)
            code, error = replies.pop(0)
            return subprocess.CompletedProcess(command, code, b"", error)

        deploy.subprocess.run = run

    def test_a_volume_this_user_may_mount_is_mounted_as_this_user(self) -> None:
        self.answer((0, b""))
        self.assertEqual(deploy.elevated("mount", "disk4s1").returncode, 0)
        self.assertEqual(self.commands, [["diskutil", "mount", "disk4s1"]])

    def test_one_this_user_may_not_is_asked_for_again_as_the_administrator(self) -> None:
        self.answer((1, b"Volume on disk4s1 failed to mount\n"), (0, b""))
        self.assertEqual(deploy.elevated("mount", "disk4s1").returncode, 0)
        self.assertEqual(self.commands[1], ["sudo", "diskutil", "mount", "disk4s1"])

    def test_sudo_turning_us_away_stops_rather_than_asking_again(self) -> None:
        self.answer((1, b"Volume on disk4s1 failed to mount\n"), (1, b"sudo: a password is required\n"))
        with self.assertRaises(SystemExit) as raised:
            deploy.elevated("mount", "disk4s1")

        self.assertIn("password is required", str(raised.exception))

    def test_diskutil_failing_under_sudo_is_the_caller_to_judge(self) -> None:
        """It may be worth another try, which sudo refusing us is not."""
        self.answer((1, b"failed to mount\n"), (1, b"Volume on disk4s1 failed to mount\n"))
        self.assertEqual(deploy.elevated("mount", "disk4s1").returncode, 1)


class PutTest(unittest.TestCase):
    """Writing one file onto the mounted volume, directories and macOS sidecars included."""

    def test_a_file_is_written_under_directories_it_needs(self) -> None:
        with tempfile.TemporaryDirectory() as point:
            deploy.put(point, "Desktop/System/Kernel", b"kernel")
            self.assertEqual((Path(point) / "Desktop/System/Kernel").read_bytes(), b"kernel")

    def test_an_existing_file_is_replaced_whole(self) -> None:
        with tempfile.TemporaryDirectory() as point:
            deploy.put(point, "Desktop/System/Kernel", b"a longer previous kernel")
            deploy.put(point, "Desktop/System/Kernel", b"kernel")
            self.assertEqual((Path(point) / "Desktop/System/Kernel").read_bytes(), b"kernel")

    def test_the_sidecar_macos_leaves_beside_it_is_removed(self) -> None:
        """A FAT volume keeps the attribute macOS puts on every file written to it in a ._ file."""
        with tempfile.TemporaryDirectory() as point:
            (Path(point) / "EFI/BOOT").mkdir(parents=True)
            (Path(point) / "EFI/BOOT/._BOOTX64.EFI").write_bytes(b"AppleDouble")
            deploy.put(point, "EFI/BOOT/BOOTX64.EFI", b"loader")
            self.assertFalse((Path(point) / "EFI/BOOT/._BOOTX64.EFI").exists())
            self.assertEqual((Path(point) / "EFI/BOOT/BOOTX64.EFI").read_bytes(), b"loader")


if __name__ == "__main__":
    unittest.main()
