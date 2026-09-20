#!/usr/bin/env python3
"""Write DesktopOS to a USB stick on macOS, and refresh one without rewriting it.

    tools/deploy.py list                                       what could be written to
    tools/deploy.py write     test --disk /dev/disk4           the whole image, once
    tools/deploy.py write     test --disk /dev/disk4 --image build-x86_64/boot-captures/example/Desktop.usb
    tools/deploy.py update    test --disk /dev/disk4           the loader and kernel, in seconds
    tools/deploy.py update    test --disk /dev/disk4 --image build-x86_64/boot-captures/example/Desktop.usb
    tools/deploy.py system    test --disk /dev/disk4           the system volume, leaving /Home alone
    tools/deploy.py boot-args test --disk /dev/disk4 --command-line "log=debug"
    tools/deploy.py log       test --disk /dev/disk4           what the loader said on its last boot

The build is named the way tools/run.py names it, and is not optional: which one reaches the
stick is the difference between a machine that says what it is doing and one that does not, and
defaulting that quietly is how the wrong one gets written.

`write` is for a stick that does not hold this system yet. Everything after it exists so that
trying a kernel again does not mean writing 180 MB and waiting: `update` copies the loader,
kernel and boot archive onto the EFI system partition. With `--image`, it also copies that
image's kernel command line.

The data volume is never written by anything but `write`, so /Home survives a refresh."""

from __future__ import annotations

import argparse
import json
import os
import plistlib
import shutil
import subprocess
import sys
import time
from collections.abc import Iterator
from contextlib import contextmanager

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from run import ARCHITECTURES, BOOT_PARTITION_OFFSET, MODES, build_directory, prepare

# What the EFI loader reads, and what has to travel together, named within the EFI system
# partition. BOOTX64.EFI and Kernel share BootInfo: a stick carrying one from this build and one
# from another boots into a version check that fails, and on hardware with no debug port that
# failure is a black screen. So `update` copies both whatever changed.
ESP_FILES = (
    ("EFI/BOOT/BOOTX64.EFI", "BOOTX64.EFI"),
    ("Desktop/System/Kernel", os.path.join("kernel", "Kernel")),
    ("Desktop/System/Boot.img", "Boot.img"),
)

COMMAND_LINE_PATH = "Desktop/System/CommandLine.txt"

# Where the EFI loader says what it found. A machine whose debug port decodes nothing has no other
# way to tell anyone; see kernel/machine/pc/efi/loader.cpp.
BOOT_LOG_PATH = "Desktop/System/BootLog.txt"

# What macOS leaves on a volume it has mounted, which is removed before the stick goes back to a
# machine that boots from it. The loader opens files by name and reads no directory, so these are
# inert rather than harmful.
MACOS_LEAVINGS = (".fseventsd", ".Spotlight-V100", ".TemporaryItems", ".Trashes")

IMAGE = "Desktop.usb"
LAYOUT = "Desktop.usb.map.json"

# A volume mounted at one of these is the running system, whatever else its disk claims about
# itself.
SYSTEM_MOUNTS = ("/", "/System/Volumes/Data", "/System/Volumes/Preboot", "/System/Volumes/VM")

# How many times a disk that will not go offline, or a volume that will not mount, is asked
# again, and how long to leave whoever is holding it between tries.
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
        # A volume of this disk mounted on a system path disqualifies the disk itself.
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
    """The disk to write to, or a listing and an exit if the choice has not been made."""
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
    """Take every volume on the disk offline, reporting whether they all went.

    A forced unmount that fails is fatal: nothing after it can open the device."""
    command = ["diskutil", "unmountDisk", *(["force"] if force else []), "/dev/" + identifier]
    result = subprocess.run(command, capture_output=True, check=False)
    if result.returncode != 0 and force:
        raise SystemExit("deploy: " + " ".join(command) + " failed:\n" + result.stderr.decode(errors="replace"))

    return result.returncode == 0


def quiesce(identifier: str) -> None:
    """Wait for the disk to go offline, forcing it on the last try.

    An unmount fails while something still holds a volume, which after a write is usually the
    mounter itself opening what it has just mounted."""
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
    """A diskutil command that may need the administrator, tried as this user first.

    Mounting the EFI system partition of a real disk is root's to do: diskutil refuses it for
    anyone else, ahead of Disk Arbitration, with nothing to say but that the volume failed to
    mount. It is not root's on a disk image, which is why the first try is unprivileged. Either
    way the volume comes up owned by the user running this, so nothing past the mount needs sudo
    -- only the mount and the unmount that closes it."""
    result = subprocess.run(["diskutil", *arguments], capture_output=True, check=False)
    if result.returncode == 0:
        return result

    print(f"deploy: diskutil {arguments[0]} needs the administrator.")
    result = subprocess.run(["sudo", "diskutil", *arguments], capture_output=True, check=False)
    # sudo turning us away is not the sort of thing that comes right on the next try, and asking
    # again is another password prompt.
    if result.returncode != 0 and b"sudo:" in result.stderr:
        raise SystemExit("deploy: " + result.stderr.decode(errors="replace").strip())

    return result


def mount(device: str) -> str:
    """Mount the volume, or return where it already is, giving the directory it is reachable at."""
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
    """The disk's EFI system partition as a directory, mounted for as long as the block runs.

    Going through the mount rather than the raw device is what keeps a refresh from racing the
    mounter: macOS mounts a FAT volume back moments after anything writes to the disk it sits on,
    so a series of raw writes finds the device busy from the second one on. One mount covers them
    all instead."""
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
    """Write one file onto the mounted volume, without the sidecar macOS leaves beside it.

    Every file written to a FAT volume here gets a com.apple.provenance attribute, which the
    filesystem keeps in an AppleDouble file named for it. Those are not ours and do not belong on
    the stick."""
    target = os.path.join(point, path)
    os.makedirs(os.path.dirname(target), exist_ok=True)
    with open(target, "wb") as into:
        into.write(content)

    sidecar = os.path.join(os.path.dirname(target), "._" + os.path.basename(target))
    if os.path.exists(sidecar):
        os.remove(sidecar)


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
    """dd one partition's worth, by block so that macOS dd has something efficient to do."""
    block = 1024 * 1024
    if source_offset % block or target_offset % block or size % block:
        raise SystemExit("deploy: a partition is not megabyte-aligned, which this cannot write.")

    print(f"deploy: writing {size // block} MiB to {target} at {target_offset // block} MiB. Ctrl-T reports progress.")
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


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument(
        "action",
        choices=("list", "write", "update", "system", "boot-args", "log"),
        help="what to do; see the description",
    )
    parser.add_argument("mode", nargs="?", choices=MODES, help="which build to write; required")
    parser.add_argument("architecture", nargs="?", default="x86_64", choices=ARCHITECTURES)
    parser.add_argument("--disk", help="the whole disk to write, as /dev/diskN")
    parser.add_argument("--image", help="a prebuilt USB image for write or update, in place of the current build")
    parser.add_argument("--command-line", default="", help="the kernel command line, for boot-args")
    parser.add_argument("--yes", action="store_true", help="do not ask before writing")
    parser.add_argument("--no-build", action="store_true", help="use what is in the build directory as it stands")
    options = parser.parse_args()

    if options.image and options.action not in ("write", "update"):
        parser.error("--image is only supported with write or update")

    # Naming no build is refused rather than assumed. Every action but the listing writes to a
    # disk, and writing the wrong build is a boot spent finding that out.
    if options.action != "list" and not options.mode:
        raise SystemExit("deploy: say which build to write: " + " or ".join(MODES) + ".")

    if options.architecture != "x86_64":
        raise SystemExit("deploy: this writes a PC boot medium; the virt board takes its kernel directly.")

    if sys.platform != "darwin":
        raise SystemExit("deploy: this drives diskutil, so it is macOS only.")

    if options.action == "list":
        chosen(None)
        return 0

    directory = build_directory(options.mode, options.architecture)
    if not options.no_build and not options.image:
        prepare(directory, options.mode, options.architecture, IMAGE)

    # Only the actions that relay a partition read the image; a refresh goes through the volume
    # the stick already has.
    image = os.path.abspath(options.image) if options.image else os.path.join(directory, IMAGE)
    if (options.image or options.action in ("write", "system")) and not os.path.exists(image):
        raise SystemExit(f"deploy: {image} is missing; build it or choose an existing image.")

    info = chosen(options.disk)
    identifier = info["DeviceIdentifier"]

    if options.action == "write":
        size = os.path.getsize(image)
        if size % (1024 * 1024):
            raise SystemExit("deploy: the image size must be a whole number of MiB.")
        confirm(info, f"overwrite the whole disk with {image}", options.yes)
        quiesce(identifier)
        copy_region(image, 0, raw(identifier), 0, size)
        subprocess.run(["sync"], check=False)
        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        print("deploy: written and ejected.")
        return 0

    if options.action == "update":
        # No confirmation: this replaces boot files on the existing EFI partition. A saved image
        # also supplies its own command line. Read everything before mounting the stick so a
        # missing source leaves it untouched.
        sources = []
        if options.image:
            for esp_path, _source in ESP_FILES:
                sources.append((esp_path, image_esp_file(image, esp_path)))
            sources.append((COMMAND_LINE_PATH, image_esp_file(image, COMMAND_LINE_PATH)))
        else:
            for esp_path, source in ESP_FILES:
                local = os.path.join(directory, source)
                if not os.path.exists(local):
                    raise SystemExit(f"deploy: {local} is missing.")

                with open(local, "rb") as handle:
                    sources.append((esp_path, handle.read()))

        with esp(identifier) as point:
            for esp_path, content in sources:
                put(point, esp_path, content)
                print(f"deploy: {esp_path}")

        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        if options.image:
            print(f"deploy: boot files and boot arguments are from {image}.")
        else:
            print("deploy: the loader, kernel and boot archive are from the selected build.")
        return 0

    if options.action == "system":
        entry = partition(directory, "desktopfs", "DESKTOPOS")
        confirm(info, f"rewrite the {entry['label']} partition", options.yes)
        quiesce(identifier)
        copy_region(image, entry["offset"], raw(identifier), entry["offset"], entry["size"])
        subprocess.run(["sync"], check=False)
        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        print(f"deploy: {entry['label']} is this build's; /Home is untouched.")
        return 0

    if options.action == "log":
        # Read from the stick rather than from the build: the point of it is what the machine
        # wrote, which is not what this host would have predicted.
        text = None
        with esp(identifier) as point:
            written = os.path.join(point, BOOT_LOG_PATH)
            if os.path.exists(written):
                with open(written, "rb") as log:
                    text = log.read()

        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        if text is None:
            raise SystemExit("deploy: the stick holds no boot log; it is written by the loader as it starts.")

        sys.stdout.write(text.decode("ascii", "replace"))
        return 0

    line = options.command_line
    with esp(identifier) as point:
        put(point, COMMAND_LINE_PATH, (line + "\n").encode())

    subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
    print(f"deploy: the kernel command line is now {line!r}. See library/commandline.md.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
