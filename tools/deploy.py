#!/usr/bin/env python3
"""Write DesktopOS to a USB stick on macOS, and refresh one without rewriting it.

    tools/deploy.py list                                       what could be written to
    tools/deploy.py write     test --disk /dev/disk4           the whole image, once
    tools/deploy.py write     test --disk /dev/disk4 --command-line "log=debug keeplog=/User/log.txt"
    tools/deploy.py write     test --disk /dev/disk4 --image out/x86_64/test/boot-captures/example/Desktop.usb
    tools/deploy.py update    test --disk /dev/disk4           the loader and kernel, in seconds
    tools/deploy.py update    test --disk /dev/disk4 --image out/x86_64/test/boot-captures/example/Desktop.usb
    tools/deploy.py system    test --disk /dev/disk4           the system volume and boot files, leaving /User alone
    tools/deploy.py boot-args test --disk /dev/disk4 --command-line "log=debug"
    tools/deploy.py user      test --disk /dev/disk4           give the data volume a new identity and make it /User
    tools/deploy.py log       test --disk /dev/disk4           what the loader said on the last boot
    tools/deploy.py log       test --disk /dev/disk4 --log-path /log.txt
                                                               also read that file on the data volume
    tools/deploy.py log       test --disk /dev/disk4 --log-path /log.txt --previous
                                                               read its previous copy instead

The mode is named as tools/run.py names it, and is required: the test and production media
differ in what the machine reports while booting, and a silent default risks writing the wrong
one. What is written comes from the mode's Desktop.usb, which the build stages in out/x86_64/<mode>.

`write` is for a stick that does not hold this system yet. The other actions avoid rewriting the
whole stick to try a new kernel: `update` copies the loader, kernel and boot archive onto the EFI
system partition, and with `--image` also that image's kernel command line. `system` rewrites
the system volume and copies the same boot files, since the boot archive names the system volume
it was built with by its seal. It writes into the stick's own system partition, so it refuses a
stick whose partition table does not have that partition where this build's layout does, large
enough for the new volume; `write` lays the stick out again.

`write`, `update`, and `system` also accept `--command-line` to set boot arguments before
ejecting. See library/commandline.md for command-line defaults and overrides.

Only `write` writes the data volume, so /User survives a refresh.

A written stick's data volume takes the rest of the stick and an identity of its own the first time the stick boots
(services/storage.md#a-first-boot), and with no user= on its command line /User is the data volume on the disk it
booted from. `user` gives a stick's data volume a new identity and puts user= naming it on the stick's command line, so
its /User is that volume whatever else is attached, and a network boot can name it the same way. Setting the command
line keeps an existing user= unless the new line names one. See services/storage.md for how /User is chosen."""

from __future__ import annotations

import argparse
import json
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import time
import uuid
from collections.abc import Iterator
from contextlib import contextmanager

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from desktopfs import BLOCK_SIZE, SUPERBLOCK, with_identity
from gpt import GPT_RESERVED_SECTORS, SECTOR_SIZE, read_partitions
from layout import ARCHITECTURES, MODES, output_directory
from mkdesktopfs import Volume
from run import BOOT_PARTITION_OFFSET, prepare

# The files the EFI loader reads, which must be updated together, relative to the EFI system partition. BOOTX64.EFI and
# Kernel share BootInfo: a stick with one from this build and one from another fails a version check at boot, which on
# hardware without a debug port is a black screen. So `update` always copies both.
ESP_FILES = ("EFI/BOOT/BOOTX64.EFI", "EFI/BOOT/Kernel", "EFI/BOOT/Boot.img")

COMMAND_LINE_PATH = "EFI/BOOT/CommandLine.txt"

# Where the EFI loader records what it found. A machine whose debug port decodes nothing has no other way to report it;
# see kernel/machine/pc/efi/loader.cpp.
BOOT_LOG_PATH = "EFI/BOOT/BootLog.txt"

# Files macOS leaves on a volume it mounted, removed before the stick is used to boot. The loader opens files by name
# and never reads directories, so they are harmless but untidy.
MACOS_LEAVINGS = (".fseventsd", ".Spotlight-V100", ".TemporaryItems", ".Trashes")

IMAGE = "Desktop.usb"
LAYOUT = "Desktop.usb.map.json"

# The label of the build's data volume, the stick's /User (meson.build's data_command).
DATA_LABEL = "User"

# A volume mounted at one of these is the running system, whatever its disk reports.
SYSTEM_MOUNTS = ("/", "/System/Volumes/Data", "/System/Volumes/Preboot", "/System/Volumes/VM")

# How many times to retry a disk that will not go offline or a volume that will not mount, and how long to wait between
# attempts.
BUSY_ATTEMPTS = 8
BUSY_PAUSE = 0.5


def diskutil(*arguments: str) -> dict:
    result = subprocess.run(["diskutil", *arguments], capture_output=True, check=False)
    if result.returncode != 0:
        raise SystemExit(
            "deploy: diskutil " + " ".join(arguments) + " failed:\n" + result.stderr.decode(errors="replace")
        )

    return plistlib.loads(result.stdout)


def refusal(info: dict) -> str | None:
    """Why this disk must not be written to, or None if it may be."""
    if info.get("Internal"):
        return "it is an internal disk"
    if not info.get("RemovableMediaOrExternalDevice") and not info.get("Ejectable"):
        return "it is neither removable nor ejectable"
    if info.get("BusProtocol") in ("PCI-Express", "SATA", "Apple Fabric"):
        return f"it is on the {info['BusProtocol']} bus"
    if info.get("MountPoint") in SYSTEM_MOUNTS:
        return "it holds the running system"
    if not info.get("WholeDisk", True):
        return "it is a partition rather than a whole disk"

    return None


def candidates() -> list[dict]:
    """Every external physical whole disk, with what diskutil says about each."""
    listing = diskutil("list", "-plist", "external", "physical")
    found = []
    for identifier in listing.get("WholeDisks", []):
        info = diskutil("info", "-plist", identifier)
        # A volume of this disk mounted at a system path disqualifies the whole disk.
        for volume in listing.get("AllDisksAndPartitions", []):
            if volume.get("DeviceIdentifier") != identifier:
                continue
            for part in volume.get("Partitions", []):
                if part.get("MountPoint") in SYSTEM_MOUNTS:
                    info["MountPoint"] = part["MountPoint"]

        info["DeviceIdentifier"] = identifier
        found.append(info)

    return found


def describe(info: dict) -> str:
    size = info.get("TotalSize", 0)
    name = info.get("MediaName", "?").strip() or "?"
    bus = info.get("BusProtocol", "?")
    return f"/dev/{info['DeviceIdentifier']}  {size / 1e9:6.1f} GB  {bus:12} {name}"


def chosen(disk: str | None) -> dict:
    """The disk to write to, or a listing and exit if none was chosen."""
    found = candidates()
    if not disk:
        if not found:
            raise SystemExit("deploy: no external disks. Plug one in, or name one with --disk.")

        print("External disks:\n")
        for info in found:
            why = refusal(info)
            print("  " + describe(info) + ("" if why is None else f"   [refused: {why}]"))

        raise SystemExit("\ndeploy: name one with --disk to write to it.")

    identifier = disk.removeprefix("/dev/")
    for info in found:
        if info["DeviceIdentifier"] == identifier:
            why = refusal(info)
            if why is not None:
                raise SystemExit(f"deploy: refusing /dev/{identifier}: {why}.")

            return info

    raise SystemExit(
        f"deploy: /dev/{identifier} is not an external physical disk. `tools/deploy.py list` says what is."
    )


def confirm(info: dict, what: str, yes: bool) -> None:
    if yes:
        return

    print(f"\nAbout to {what}:\n\n  {describe(info)}\n")
    for part in info.get("Partitions", []) or []:
        print(f"    {part}")

    print("Everything on it that this does not write is lost.")
    typed = input(f"Type {info['DeviceIdentifier']} to continue: ").strip()
    if typed != info["DeviceIdentifier"]:
        raise SystemExit("deploy: not confirmed.")


def layout(directory: str) -> list[dict]:
    path = os.path.join(directory, LAYOUT)
    if not os.path.exists(path):
        raise SystemExit(f"deploy: {path} is missing; build {IMAGE} first.")

    with open(path, encoding="utf-8") as source:
        return json.load(source)["partitions"]


def partition(directory: str, kind: str, label: str | None = None) -> dict:
    for entry in layout(directory):
        if entry["kind"] == kind and (label is None or entry["label"] == label):
            return entry

    raise SystemExit(f"deploy: {IMAGE} has no {label or kind} partition.")


def raw(identifier: str) -> str:
    """The unbuffered device, which writes an order of magnitude faster than the buffered one."""
    return "/dev/r" + identifier


def unmount(identifier: str, force: bool = False) -> bool:
    """Takes every volume on the disk offline, returning whether all went.

    A failed forced unmount is fatal, since nothing after it can open the device.
    """
    command = ["diskutil", "unmountDisk", *(["force"] if force else []), "/dev/" + identifier]
    result = subprocess.run(command, capture_output=True, check=False)
    if result.returncode != 0 and force:
        raise SystemExit("deploy: " + " ".join(command) + " failed:\n" + result.stderr.decode(errors="replace"))

    return result.returncode == 0


def quiesce(identifier: str) -> None:
    """Waits for the disk to go offline, forcing it on the last attempt.

    Unmounting fails while something holds a volume, which after a write is usually the mounter itself opening what it
    just mounted.
    """
    for attempt in range(BUSY_ATTEMPTS):
        if unmount(identifier, force=attempt == BUSY_ATTEMPTS - 1):
            return

        time.sleep(BUSY_PAUSE)


def esp_device(identifier: str) -> str:
    """The disk's EFI system partition, as diskutil names it."""
    listing = diskutil("list", "-plist", "/dev/" + identifier)
    found = [
        part["DeviceIdentifier"]
        for disk in listing.get("AllDisksAndPartitions", [])
        if disk.get("DeviceIdentifier") == identifier
        for part in disk.get("Partitions", [])
        if part.get("Content") == "EFI"
    ]
    if len(found) != 1:
        raise SystemExit(
            f"deploy: /dev/{identifier} has {len(found)} EFI system partitions rather than one. "
            "`tools/deploy.py write` lays out a stick this can refresh."
        )

    return found[0]


def elevated(*arguments: str) -> subprocess.CompletedProcess:
    """A diskutil command that may need administrator rights, tried unprivileged first.

    Mounting a real disk's EFI system partition requires root: diskutil refuses it for other users before Disk
    Arbitration is involved, reporting only that the volume failed to mount. Disk images do not require root, so the
    first attempt is unprivileged. Either way the volume is owned by the invoking user, so only the mount and the final
    unmount need sudo.
    """
    result = subprocess.run(["diskutil", *arguments], capture_output=True, check=False)
    if result.returncode == 0:
        return result

    print(f"deploy: diskutil {arguments[0]} needs the administrator.")
    result = subprocess.run(["sudo", "diskutil", *arguments], capture_output=True, check=False)
    # A sudo refusal will not resolve itself on retry, and retrying means another password prompt.
    if result.returncode != 0 and b"sudo:" in result.stderr:
        raise SystemExit("deploy: " + result.stderr.decode(errors="replace").strip())

    return result


def mount(device: str) -> str:
    """Mounts the volume, or finds where it is already mounted, returning its directory."""
    for attempt in range(BUSY_ATTEMPTS):
        point = diskutil("info", "-plist", device).get("MountPoint")
        if point:
            return point

        result = elevated("mount", device)
        if result.returncode != 0:
            if attempt == BUSY_ATTEMPTS - 1:
                raise SystemExit(f"deploy: cannot mount {device}:\n" + result.stderr.decode(errors="replace"))

            time.sleep(BUSY_PAUSE)

    raise SystemExit(f"deploy: {device} mounted nowhere diskutil will name.")


@contextmanager
def esp(identifier: str) -> Iterator[str]:
    """The disk's EFI system partition as a directory, mounted for the duration of the block.

    Using the mount rather than the raw device avoids racing the mounter: macOS remounts a FAT volume moments after
    anything writes to its disk, so a series of raw writes finds the device busy from the second write on. One mount
    covers them all.
    """
    device = esp_device(identifier)
    point = mount(device)
    try:
        yield point
    finally:
        for name in MACOS_LEAVINGS:
            shutil.rmtree(os.path.join(point, name), ignore_errors=True)

        result = elevated("unmount", device)
        if result.returncode != 0:
            sys.stderr.write(result.stderr.decode(errors="replace"))
            sys.stderr.write(f"deploy: {device} would not unmount; what was written may still be cached.\n")


def put(point: str, path: str, content: bytes) -> None:
    """Writes one file onto the mounted volume, without the sidecar macOS creates beside it.

    Every file written to a FAT volume here gets a com.apple.provenance attribute, which the file system stores in an
    AppleDouble file. Those are not part of the image and do not belong on the stick.
    """
    target = os.path.join(point, path)
    os.makedirs(os.path.dirname(target), exist_ok=True)
    with open(target, "wb") as into:
        into.write(content)

    sidecar = os.path.join(os.path.dirname(target), "._" + os.path.basename(target))
    if os.path.exists(sidecar):
        os.remove(sidecar)


def read_command_line(point: str) -> str:
    path = os.path.join(point, COMMAND_LINE_PATH)
    if not os.path.exists(path):
        return ""

    with open(path, encoding="utf-8", errors="replace") as source:
        return source.read().strip()


def with_user(line: str, user: str | None) -> str:
    """`line` with user= set to `user`, or with no user= at all when it is None."""
    words = [word for word in line.split() if not word.startswith("user=")]
    return " ".join(words + ([f"user={user}"] if user else []))


def put_command_line(point: str, line: str) -> None:
    """Sets the stick's kernel command line, keeping its user= unless `line` names one.

    The user= a stick carries names its own data volume, which no build or image knows, so replacing the rest of the
    line must not lose it.
    """
    if not any(word.startswith("user=") for word in line.split()):
        kept = [word for word in read_command_line(point).split() if word.startswith("user=")]
        line = " ".join(line.split() + kept[-1:])

    put(point, COMMAND_LINE_PATH, (line + "\n").encode())
    print(f"deploy: the kernel command line is now {line!r}. See library/commandline.md.")


def renew_user(identifier: str, entry: dict) -> str:
    """Gives the stick's data volume a new UUID and returns its identity as user= names it.

    Only the superblock changes, so what the volume holds is kept. The disk must be offline.
    """
    block = entry["offset"] // BLOCK_SIZE
    result = subprocess.run(
        ["sudo", "dd", f"if={raw(identifier)}", f"bs={BLOCK_SIZE}", f"iseek={block}", "count=1"],
        capture_output=True,
        check=False,
    )
    if result.returncode != 0 or len(result.stdout) != BLOCK_SIZE:
        raise SystemExit("deploy: reading the data volume failed:\n" + result.stderr.decode(errors="replace"))

    identity = uuid.uuid4()
    try:
        renamed = with_identity(result.stdout, identity.bytes)
    except ValueError as error:
        raise SystemExit(f"deploy: the {entry['label']} partition is {error}.") from None

    # Both copies: the superblock is at the volume's first block and its last.
    (_, _, _, blocks, *_) = SUPERBLOCK.unpack_from(renamed, 0)
    with tempfile.NamedTemporaryFile() as held:
        held.write(renamed)
        held.flush()
        for at in (block, block + blocks - 1):
            subprocess.run(
                [
                    "sudo",
                    "dd",
                    f"if={held.name}",
                    f"of={raw(identifier)}",
                    f"bs={BLOCK_SIZE}",
                    f"oseek={at}",
                    "count=1",
                ],
                capture_output=True,
                check=True,
            )

    return f"desktopfs:{identity}"


def image_esp_file(image: str, path: str) -> bytes:
    environment = dict(os.environ)
    environment["MTOOLS_SKIP_CHECK"] = "1"
    result = subprocess.run(
        ["mcopy", "-i", f"{image}@@{BOOT_PARTITION_OFFSET}", f"::{path}", "-"],
        capture_output=True,
        env=environment,
        check=False,
    )
    if result.returncode != 0:
        raise SystemExit(f"deploy: could not read {path} from {image}:\n" + result.stderr.decode(errors="replace"))

    return result.stdout


def copy_region(source: str, source_offset: int, target: str, target_offset: int, size: int) -> None:
    """Copies one partition with dd, by block, so macOS dd can do it efficiently."""
    block = 1024 * 1024
    if source_offset % block or target_offset % block or size % block:
        raise SystemExit("deploy: a partition is not megabyte-aligned, which this cannot write.")

    print(f"deploy: writing {size // block} MB to {target} at {target_offset // block} MB. Ctrl-T reports progress.")
    subprocess.run(
        [
            "sudo",
            "dd",
            f"if={source}",
            f"of={target}",
            f"bs={block}",
            f"iseek={source_offset // block}",
            f"oseek={target_offset // block}",
            f"count={size // block}",
        ],
        check=True,
    )


def partition_table(identifier: str) -> list[tuple[str, int, int]] | None:
    """The partitions the stick's own GPT lists, as gpt.read_partitions gives them."""
    result = subprocess.run(
        ["sudo", "dd", f"if={raw(identifier)}", f"bs={SECTOR_SIZE}", f"count={GPT_RESERVED_SECTORS + 1}"],
        capture_output=True,
        check=False,
    )
    if result.returncode != 0:
        raise SystemExit("deploy: reading the partition table failed:\n" + result.stderr.decode(errors="replace"))

    return read_partitions(result.stdout)


def system_extent(table: list[tuple[str, int, int]] | None, entry: dict) -> int:
    """How much of the system partition `system` writes: the new volume, in whole megabytes.

    The build's layout says where the partition is, which is only where the stick has it if the stick was written with
    the same layout. A partition elsewhere, or one too small for this build's volume, would have the copy run over
    whatever follows it, which is the stick's /User.
    """
    block = 1024 * 1024
    size = (entry["volumeSize"] + block - 1) // block * block
    if table is None:
        raise SystemExit("deploy: the stick has no partition table this can read; `write` lays it out.")

    for name, offset, length in table:
        if name != entry["label"]:
            continue
        if offset != entry["offset"]:
            raise SystemExit(
                f"deploy: the stick's {name} partition is at {offset}, not {entry['offset']};"
                " `write` lays it out again."
            )
        if length < size:
            raise SystemExit(
                f"deploy: the stick's {name} partition is {length} bytes, and this build's system volume needs {size};"
                " `write` lays it out again."
            )
        return size

    raise SystemExit(f"deploy: the stick has no {entry['label']} partition; `write` lays it out.")


def system_log(identifier: str, entry: dict, path: str) -> bytes | None:
    """A kept log at a path in the stick's data partition, or None if it has none.

    The data volume is desktopfs, which macOS cannot mount, so the partition is read whole through the raw device.
    """
    block = 1024 * 1024
    quiesce(identifier)
    result = subprocess.run(
        [
            "sudo",
            "dd",
            f"if={raw(identifier)}",
            f"bs={block}",
            f"iseek={entry['offset'] // block}",
            f"count={entry['size'] // block}",
        ],
        capture_output=True,
        check=False,
    )
    if result.returncode != 0:
        raise SystemExit("deploy: reading the data partition failed:\n" + result.stderr.decode(errors="replace"))

    try:
        return Volume(result.stdout).file(path)
    except SystemExit:
        return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument(
        "action",
        choices=("list", "write", "update", "system", "boot-args", "user", "log"),
        help="what to do; see the description",
    )
    parser.add_argument("mode", nargs="?", choices=MODES, help="which build to write; required")
    parser.add_argument("architecture", nargs="?", default="x86_64", choices=ARCHITECTURES)
    parser.add_argument("--disk", help="the whole disk to write, as /dev/diskN")
    parser.add_argument("--image", help="a prebuilt USB image for write or update, in place of the current build")
    parser.add_argument("--command-line", help="the kernel command line, for write, update, system or boot-args")
    parser.add_argument("--yes", action="store_true", help="do not ask before writing")
    parser.add_argument("--no-build", action="store_true", help="use what the last build staged")
    parser.add_argument("--log-path", help="for log, an absolute path within the stick's data volume")
    parser.add_argument("--previous", action="store_true", help="for log, read --log-path plus .previous")
    options = parser.parse_args()

    if options.image and options.action not in ("write", "update"):
        parser.error("--image is only supported with write or update")

    if options.command_line is not None and options.action not in ("write", "update", "system", "boot-args"):
        parser.error("--command-line is only supported with write, update, system or boot-args")

    if options.log_path is not None and options.action != "log":
        parser.error("--log-path is only supported with log")
    if options.log_path is not None and not options.log_path.startswith("/"):
        parser.error("--log-path must be an absolute path within the data volume")
    if options.previous and options.log_path is None:
        parser.error("--previous requires --log-path")

    # A build must be named rather than assumed: it selects the files to deploy and the layout used to read logs.
    if options.action != "list" and not options.mode:
        raise SystemExit("deploy: say which build to write: " + " or ".join(MODES) + ".")

    if options.architecture != "x86_64":
        raise SystemExit("deploy: this writes a PC boot medium; the virt board takes its kernel directly.")

    if sys.platform != "darwin":
        raise SystemExit("deploy: this drives diskutil, so it is macOS only.")

    if options.action == "list":
        chosen(None)
        return 0

    directory = output_directory(options.architecture, options.mode)
    if not options.no_build and not options.image:
        prepare(options.mode, options.architecture, IMAGE)

    # Only actions that copy files read the image; the others go through the stick's existing volumes.
    image = os.path.abspath(options.image) if options.image else os.path.join(directory, IMAGE)
    if (options.image or options.action in ("write", "update", "system")) and not os.path.exists(image):
        raise SystemExit(f"deploy: {image} is missing; build it or choose an existing image.")

    info = chosen(options.disk)
    identifier = info["DeviceIdentifier"]

    if options.action == "write":
        size = os.path.getsize(image)
        if size % (1024 * 1024):
            raise SystemExit("deploy: the image size must be a whole number of MB.")
        confirm(info, f"overwrite the whole disk with {image}", options.yes)
        quiesce(identifier)
        copy_region(image, 0, raw(identifier), 0, size)
        subprocess.run(["sync"], check=False)
        if options.command_line is not None:
            quiesce(identifier)
            with esp(identifier) as point:
                put_command_line(point, options.command_line)
        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        print("deploy: written and ejected.")
        return 0

    if options.action == "update":
        # No confirmation: this replaces boot files on the existing EFI partition. Read sources before mounting the
        # stick, so a missing source leaves it untouched. Explicit boot arguments take precedence over a saved image.
        sources = [(esp_path, image_esp_file(image, esp_path)) for esp_path in ESP_FILES]
        arguments_from_image = bool(options.image) and options.command_line is None
        if arguments_from_image:
            options.command_line = image_esp_file(image, COMMAND_LINE_PATH).decode(errors="replace").strip()

        with esp(identifier) as point:
            for esp_path, content in sources:
                put(point, esp_path, content)
                print(f"deploy: {esp_path}")
            if options.command_line is not None:
                put_command_line(point, options.command_line)

        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        if options.image:
            what = "boot files and boot arguments" if arguments_from_image else "boot files"
            print(f"deploy: {what} are from {image}.")
        else:
            print("deploy: the loader, kernel and boot archive are from the selected build.")
        return 0

    if options.action == "system":
        # The boot files go with the volume: the archive names the system volume by the seal of the one built with it,
        # so a new volume beside an old archive is a stick that finds no system. Read them before writing anything.
        boot_files = [(esp_path, image_esp_file(image, esp_path)) for esp_path in ESP_FILES]
        entry = partition(directory, "desktopfs", "DESKTOPOS")
        size = system_extent(partition_table(identifier), entry)
        confirm(info, f"rewrite the {entry['label']} partition and the boot files", options.yes)
        quiesce(identifier)
        copy_region(image, entry["offset"], raw(identifier), entry["offset"], size)
        subprocess.run(["sync"], check=False)
        with esp(identifier) as point:
            for esp_path, content in boot_files:
                put(point, esp_path, content)
            if options.command_line is not None:
                put_command_line(point, options.command_line)
        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        print(f"deploy: {entry['label']} is this build's; /User is untouched.")
        return 0

    if options.action == "user":
        entry = partition(directory, "desktopfs", DATA_LABEL)
        confirm(info, f"give the {entry['label']} partition a new identity and make it /User", options.yes)
        quiesce(identifier)
        user = renew_user(identifier, entry)
        subprocess.run(["sync"], check=False)
        with esp(identifier) as point:
            put_command_line(point, with_user(read_command_line(point), user))

        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        print(f"deploy: {entry['label']} is now {user}; a network boot names it with user={user}.")
        return 0

    if options.action == "log":
        # Read from the stick rather than the build, since the point is what the machine wrote.
        text = None
        if not options.previous:
            with esp(identifier) as point:
                written = os.path.join(point, BOOT_LOG_PATH)
                if os.path.exists(written):
                    with open(written, "rb") as log:
                        text = log.read()

        kept = None
        if options.log_path is not None:
            path = options.log_path + (".previous" if options.previous else "")
            kept = system_log(identifier, partition(directory, "desktopfs", DATA_LABEL), path)
        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        if text is None and kept is None:
            raise SystemExit("deploy: the stick holds no requested log.")

        if text is not None:
            sys.stdout.write("== The loader's log ==\n" + text.decode("ascii", "replace") + "\n")
        if kept is not None:
            which = "previous boot's" if options.previous else "system's"
            sys.stdout.write(f"== The {which} log ==\n" + kept.decode("utf-8", "replace"))
        return 0

    with esp(identifier) as point:
        put_command_line(point, options.command_line or "")

    subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
    return 0


if __name__ == "__main__":
    sys.exit(main())
