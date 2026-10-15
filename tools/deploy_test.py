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
import uuid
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
desktopfs = sys.modules["desktopfs"]

PARTITIONS = [
    {"label": "BOOT", "kind": "esp", "offset": 1048576, "size": 50331648},
    {"label": "DESKTOPOS", "kind": "desktopfs", "offset": 51380224, "size": 268435456, "volumeSize": 70004736},
    {"label": "Data", "kind": "desktopfs", "offset": 319815680, "size": 67108864, "volumeSize": 67108864},
]

# A stick written with that layout, as its partition table reads.
STICK_TABLE = [(entry["label"], entry["offset"], entry["size"]) for entry in PARTITIONS]

# What renew_user returns in tests that do not read a disk.
USER_IDENTITY = "desktopfs:00000000-0000-4000-8000-000000000000"


def stick(**overrides) -> dict:
    """What diskutil reports for a USB stick, the only kind of disk that may be written."""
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
            self.assertNotEqual(entry["offset"], 319815680)

    def test_a_missing_layout_is_an_error_rather_than_a_guess(self) -> None:
        with tempfile.TemporaryDirectory() as directory, self.assertRaises(SystemExit):
            deploy.partition(directory, "esp")

    def test_a_partition_that_is_not_there_is_an_error(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            with open(Path(directory) / deploy.LAYOUT, "w", encoding="utf-8") as into:
                json.dump({"partitions": PARTITIONS}, into)

            with self.assertRaises(SystemExit):
                deploy.partition(directory, "desktopfs", "Nothing")


class SystemExtentTest(unittest.TestCase):
    """How much `system` writes, and the sticks it must not write to at all."""

    ENTRY = PARTITIONS[1]

    def test_the_volume_is_written_in_whole_megabytes(self) -> None:
        self.assertEqual(deploy.system_extent(STICK_TABLE, self.ENTRY), 67 * 1024 * 1024)

    def test_a_partition_elsewhere_is_refused(self) -> None:
        moved = [(name, offset + 1024 * 1024, size) for name, offset, size in STICK_TABLE]
        with self.assertRaises(SystemExit):
            deploy.system_extent(moved, self.ENTRY)

    def test_a_partition_smaller_than_the_volume_is_refused(self) -> None:
        # A stick laid out when the system volume was a fixed 64 MB, so its data volume follows at once.
        old = [("BOOT", 1048576, 50331648), ("DESKTOPOS", 51380224, 67108864), ("Data", 118489088, 67108864)]
        with self.assertRaises(SystemExit):
            deploy.system_extent(old, self.ENTRY)

    def test_a_stick_without_the_partition_or_a_table_is_refused(self) -> None:
        for table in (None, [entry for entry in STICK_TABLE if entry[0] != "DESKTOPOS"]):
            with self.assertRaises(SystemExit):
                deploy.system_extent(table, self.ENTRY)

    def test_an_image_mkdiskimage_wrote_takes_its_own_system_volume(self) -> None:
        tools = Path(__file__).parent
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "file").write_bytes(b"contents")
            for name, extra in (("Desktop.img", ["--seal"]), ("Data.img", ["--size", str(4 * 1024 * 1024)])):
                subprocess.run(
                    [sys.executable, str(tools / "mkdesktopfs.py"), "--output", str(root / name),
                     "--label", name.removesuffix(".img"), "--partition-offset", "1048576",
                     "--entry", "/file", str(root / "file"), *extra],
                    check=True,
                )  # fmt: skip
            subprocess.run(
                [sys.executable, str(tools / "mkdiskimage.py"), "--output", str(root / deploy.IMAGE),
                 "--map", str(root / deploy.LAYOUT),
                 "--volume", str(root / "Desktop.img"), "--volume", str(root / "Data.img")],
                check=True,
            )  # fmt: skip

            entry = deploy.partition(directory, "desktopfs", "Desktop")
            with open(root / deploy.IMAGE, "rb") as handle:
                table = deploy.read_partitions(handle.read((deploy.GPT_RESERVED_SECTORS + 1) * deploy.SECTOR_SIZE))

        self.assertEqual(entry["size"], 256 * 1024 * 1024, "the system volume has a slot larger than itself")
        self.assertLess(entry["volumeSize"], 1024 * 1024)
        self.assertEqual(deploy.system_extent(table, entry), 1024 * 1024)
        data = [length for name, _, length in table if name == "Data"]
        self.assertEqual(data, [4 * 1024 * 1024], "a volume that is not sealed fills its partition")


class ArgumentTest(unittest.TestCase):
    """Which build is written, which must never be inferred."""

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
        """An extra word must not be ignored, or `write test` would write the production image."""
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

    def test_read_only_actions_reject_command_line_before_accessing_a_disk(self) -> None:
        for action in ("list", "log"):
            with self.subTest(action=action):
                code, output = self.run_deploy(action, "test", "--command-line", "")
                self.assertEqual(code, 2)
                self.assertIn("--command-line is only supported with write, update, system or boot-args", output)

    def test_a_saved_image_is_written_without_rebuilding(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "Desktop.usb"
            with image.open("wb") as into:
                into.truncate(1024 * 1024)
            (Path(directory) / deploy.LAYOUT).write_text(json.dumps({"partitions": PARTITIONS}))

            arguments = ["deploy.py", "write", "test", "x86_64", "--disk", "/dev/disk4", "--image", str(image)]
            with (
                mock.patch.object(deploy.sys, "argv", arguments),
                mock.patch.object(deploy.sys, "platform", "darwin"),
                mock.patch.object(deploy, "build_directory", return_value=directory),
                mock.patch.object(deploy, "prepare") as prepare,
                mock.patch.object(deploy, "chosen", return_value=stick()),
                mock.patch.object(deploy, "confirm"),
                mock.patch.object(deploy, "quiesce"),
                mock.patch.object(deploy, "copy_region") as copy_region,
                mock.patch.object(deploy, "renew_user", return_value=USER_IDENTITY) as renew_user,
                mock.patch.object(deploy, "esp", return_value=contextlib.nullcontext(directory)),
                mock.patch.object(deploy.subprocess, "run"),
                contextlib.redirect_stdout(io.StringIO()),
            ):
                self.assertEqual(deploy.main(), 0)

            prepare.assert_not_called()
            copy_region.assert_called_once_with(str(image), 0, "/dev/rdisk4", 0, 1024 * 1024)
            renew_user.assert_called_once_with("disk4", PARTITIONS[2])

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
                contextlib.redirect_stdout(io.StringIO()),
            ):
                self.assertEqual(deploy.main(), 0)

            prepare.assert_not_called()
            self.assertEqual(read_file.call_args_list, [mock.call(str(image), path) for path in source_paths])
            # The command line is written as one line of text.
            expected = [mock.call(directory, path, contents[path]) for path, _source in deploy.ESP_FILES]
            expected.append(mock.call(directory, deploy.COMMAND_LINE_PATH, contents[deploy.COMMAND_LINE_PATH] + b"\n"))
            self.assertEqual(put.call_args_list, expected)


class CommandLineTest(unittest.TestCase):
    """Deployment defaults, overrides, and ordering without touching a real disk."""

    def deploy_action(self, action: str, line: str | None, saved_image: bool = False):
        events = []
        reads = []
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            image = root / deploy.IMAGE
            with image.open("wb") as into:
                into.truncate(1024 * 1024)
            (root / deploy.LAYOUT).write_text(json.dumps({"partitions": PARTITIONS}))
            for _esp_path, source in deploy.ESP_FILES:
                target = root / source
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(b"build file")

            point = root / "mounted"
            deploy.put(str(point), deploy.COMMAND_LINE_PATH, b"existing arguments\n")

            @contextlib.contextmanager
            def esp(_identifier):
                events.append("mount")
                yield str(point)
                events.append("unmount")

            def copy_region(*_args):
                events.append("copy")
                if action == "write":
                    deploy.put(str(point), deploy.COMMAND_LINE_PATH, b"image arguments\n")

            def image_file(_image, path):
                reads.append(path)
                return b"image arguments\n" if path == deploy.COMMAND_LINE_PATH else b"image file"

            def run(command, **_kwargs):
                events.append(command[1] if command[0] == "diskutil" else command[0])

            def renew_user(_identifier, _entry):
                events.append("renew")
                return USER_IDENTITY

            arguments = ["deploy.py", action, "test", "--disk", "/dev/disk4", "--no-build", "--yes"]
            if line is not None:
                arguments.extend(["--command-line", line])
            if saved_image:
                arguments.extend(["--image", str(image)])
            output = io.StringIO()
            with (
                mock.patch.object(deploy.sys, "argv", arguments),
                mock.patch.object(deploy.sys, "platform", "darwin"),
                mock.patch.object(deploy, "build_directory", return_value=directory),
                mock.patch.object(deploy, "chosen", return_value=stick()),
                mock.patch.object(deploy, "quiesce"),
                mock.patch.object(deploy, "partition_table", return_value=STICK_TABLE),
                mock.patch.object(deploy, "copy_region", side_effect=copy_region),
                mock.patch.object(deploy, "image_esp_file", side_effect=image_file),
                mock.patch.object(deploy, "esp", side_effect=esp),
                mock.patch.object(deploy, "renew_user", side_effect=renew_user),
                mock.patch.object(deploy.subprocess, "run", side_effect=run),
                contextlib.redirect_stdout(output),
            ):
                self.assertEqual(deploy.main(), 0)

            content = (point / deploy.COMMAND_LINE_PATH).read_bytes()
            return content, events, reads, output.getvalue()

    def test_explicit_arguments_are_written_before_ejecting(self) -> None:
        for action in ("write", "update", "system", "boot-args"):
            for line in ("log=debug keeplog=/Volumes/Data/log.txt", ""):
                with self.subTest(action=action, line=line):
                    content, events, _reads, _output = self.deploy_action(action, line)
                    # A written stick's data volume is new, so its user= comes with it rather than from the line.
                    expected = deploy.with_user(line, USER_IDENTITY) if action == "write" else line
                    self.assertEqual(content, (expected + "\n").encode())
                    self.assertEqual(events.count("mount"), 1)
                    self.assertEqual(events[-2:], ["unmount", "eject"])
                    if action == "write":
                        self.assertEqual(events[:5], ["copy", "sync", "renew", "sync", "mount"])
                    if action == "system":
                        self.assertEqual(events[:3], ["copy", "sync", "mount"])

    def test_omitting_arguments_keeps_each_actions_default(self) -> None:
        for action, expected in (
            ("write", f"image arguments user={USER_IDENTITY}\n".encode()),
            ("update", b"existing arguments\n"),
            ("system", b"existing arguments\n"),
            ("boot-args", b"\n"),
        ):
            with self.subTest(action=action):
                content, _events, _reads, _output = self.deploy_action(action, None)
                self.assertEqual(content, expected)

    def test_explicit_arguments_override_saved_images(self) -> None:
        for action in ("write", "update"):
            for line in ("log=debug", ""):
                with self.subTest(action=action, line=line):
                    content, _events, reads, output = self.deploy_action(action, line, saved_image=True)
                    expected = deploy.with_user(line, USER_IDENTITY) if action == "write" else line
                    self.assertEqual(content, (expected + "\n").encode())
                    self.assertNotIn(deploy.COMMAND_LINE_PATH, reads)
                    self.assertNotIn("boot files and boot arguments are from", output)

    def test_saved_image_update_supplies_arguments_when_omitted(self) -> None:
        content, _events, reads, output = self.deploy_action("update", None, saved_image=True)
        self.assertEqual(content, b"image arguments\n")
        self.assertIn(deploy.COMMAND_LINE_PATH, reads)
        self.assertIn("boot files and boot arguments are from", output)


class RenewUserTest(unittest.TestCase):
    """Giving a written stick's data volume an identity no other stick shares."""

    def renew(self, superblock: bytes) -> tuple[str, list[list[str]], bytes | None]:
        commands = []
        written = None

        def run(command, **_kwargs):
            nonlocal written
            commands.append(command)
            if any(word.startswith("of=") for word in command):
                source = next(word for word in command if word.startswith("if="))[3:]
                written = Path(source).read_bytes()
            return subprocess.CompletedProcess(command, 0, superblock, b"")

        with mock.patch.object(deploy.subprocess, "run", side_effect=run):
            user = deploy.renew_user("disk4", PARTITIONS[2])

        return user, commands, written

    def test_the_superblock_is_rewritten_in_place_with_the_identity_returned(self) -> None:
        superblock = desktopfs.MAGIC + bytes(desktopfs.BLOCK_SIZE - len(desktopfs.MAGIC))
        user, commands, written = self.renew(superblock)

        block = f"{PARTITIONS[2]['offset'] // desktopfs.BLOCK_SIZE}"
        self.assertIn(f"iseek={block}", commands[0])
        self.assertIn(f"oseek={block}", commands[1])
        self.assertIn("of=/dev/rdisk4", commands[1])

        self.assertTrue(user.startswith("desktopfs:"))
        identity = uuid.UUID(user.removeprefix("desktopfs:"))
        offset = desktopfs.SUPERBLOCK_UUID_OFFSET
        self.assertEqual(written, desktopfs.with_identity(superblock, identity.bytes))
        self.assertEqual(written[offset : offset + 16], identity.bytes)

    def test_each_renewal_is_a_different_identity(self) -> None:
        superblock = desktopfs.MAGIC + bytes(desktopfs.BLOCK_SIZE - len(desktopfs.MAGIC))
        self.assertNotEqual(self.renew(superblock)[0], self.renew(superblock)[0])

    def test_a_partition_that_is_not_desktopfs_is_left_alone(self) -> None:
        with self.assertRaises(SystemExit) as raised:
            self.renew(bytes(desktopfs.BLOCK_SIZE))

        self.assertIn("Data", str(raised.exception))

    def test_a_short_read_is_an_error(self) -> None:
        with self.assertRaises(SystemExit):
            self.renew(desktopfs.MAGIC)


class EspFilesTest(unittest.TestCase):
    def test_the_loader_and_the_kernel_travel_together(self) -> None:
        """They share BootInfo, so a stick carrying one of each from different builds will not boot."""
        paths = [image for image, _ in deploy.ESP_FILES]
        self.assertIn("EFI/BOOT/BOOTX64.EFI", paths)
        self.assertIn("EFI/BOOT/Kernel", paths)
        self.assertIn("EFI/BOOT/Boot.img", paths)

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
            deploy.put(point, "EFI/BOOT/Kernel", b"kernel")
            self.assertEqual((Path(point) / "EFI/BOOT/Kernel").read_bytes(), b"kernel")

    def test_an_existing_file_is_replaced_whole(self) -> None:
        with tempfile.TemporaryDirectory() as point:
            deploy.put(point, "EFI/BOOT/Kernel", b"a longer previous kernel")
            deploy.put(point, "EFI/BOOT/Kernel", b"kernel")
            self.assertEqual((Path(point) / "EFI/BOOT/Kernel").read_bytes(), b"kernel")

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
