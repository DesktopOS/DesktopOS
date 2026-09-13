#!/usr/bin/env python3
"""Write DesktopOS to a USB stick on macOS, and refresh one without rewriting it.

    tools/deploy.py list                                       what could be written to
    tools/deploy.py write     test --disk /dev/disk4           the whole image, once
    tools/deploy.py update    test --disk /dev/disk4           the loader and kernel, in seconds
    tools/deploy.py system    test --disk /dev/disk4           the system volume, leaving /Home alone
    tools/deploy.py boot-args test --disk /dev/disk4 --command-line "log=debug"
    tools/deploy.py log       test --disk /dev/disk4           what the loader said on its last boot

The build is named the way tools/run.py names it, and is not optional: which one reaches the
stick is the difference between a machine that says what it is doing and one that does not, and
defaulting that quietly is how the wrong one gets written.

`write` is for a stick that does not hold this system yet. Everything after it exists so that
trying a kernel again does not mean writing 180 MB and waiting: `update` copies three files onto
the EFI system partition, which is what a kernel or boot-archive change amounts to.

The data volume is never written by anything but `write`, so /Home survives a refresh."""

from __future__ import annotations

import argparse
import json
import os
import plistlib
import subprocess
import sys
import time
from collections.abc import Callable

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from run import ARCHITECTURES, MODES, build_directory, prepare

# What the EFI loader reads, and what has to travel together. BOOTX64.EFI and Kernel share
# BootInfo: a stick carrying one from this build and one from another boots into a version check
# that fails, and on hardware with no debug port that failure is a black screen. So `update`
# copies both whatever changed.
ESP_FILES = (
    ("::/EFI/BOOT/BOOTX64.EFI", "BOOTX64.EFI"),
    ("::/Desktop/System/Kernel", os.path.join("kernel", "Kernel")),
    ("::/Desktop/System/Boot.img", "Boot.img"),
)

COMMAND_LINE_PATH = "::/Desktop/System/CommandLine.txt"

# Where the EFI loader says what it found. A machine whose debug port decodes nothing has no other
# way to tell anyone; see kernel/machine/pc/efi/loader.cpp.
BOOT_LOG_PATH = "::/Desktop/System/BootLog.txt"

IMAGE = "Desktop.usb"
LAYOUT = "Desktop.usb.map.json"

# A volume mounted at one of these is the running system, whatever else its disk claims about
# itself.
SYSTEM_MOUNTS = ("/", "/System/Volumes/Data", "/System/Volumes/Preboot", "/System/Volumes/VM")

# macOS mounts a FAT volume back moments after anything writes to the disk it sits on, so an
# unmount holds for one device open and the open after it finds the volume returned. How many
# times a command against the raw device is put back behind a fresh unmount before giving up, and
# how long to leave the mounter to finish what it started between tries.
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


def busy(message: bytes) -> bool:
    lowered = message.decode(errors="replace").lower()
    return "resource busy" in lowered or "device busy" in lowered


def on_disk(identifier: str, run: Callable[[], subprocess.CompletedProcess]) -> subprocess.CompletedProcess:
    """Run one command against the raw device, unmounting the disk before each try.

    The unmount is per command rather than per run: macOS mounts the volumes back as soon as the
    command before this one closed the device, and even a fresh unmount can lose the race with the
    mounter, so a command that says the device is busy is put back behind another one. Whatever the
    command makes of its own failures is left to the caller; only busy is retried here."""
    for _ in range(BUSY_ATTEMPTS):
        quiesce(identifier)
        result = run()
        if result.returncode == 0 or not busy(result.stderr):
            return result

        time.sleep(BUSY_PAUSE)

    raise SystemExit(
        f"deploy: /dev/{identifier} stayed busy through {BUSY_ATTEMPTS} unmounts. Close whatever is "
        "reading it -- a Finder window on one of its volumes is enough -- and try again."
    )


def mtools(identifier: str, offset: int, *arguments: str, stdin: bytes | None = None) -> None:
    environment = dict(os.environ)
    # As tools/mkfatimage.py sets it: mtools otherwise refuses an image whose sector count is not a
    # whole number of tracks, which is true of every image whose size is a round number of bytes.
    environment["MTOOLS_SKIP_CHECK"] = "1"
    command = ["sudo", arguments[0], "-i", f"{raw(identifier)}@@{offset:d}", *arguments[1:]]
    result = on_disk(
        identifier,
        lambda: subprocess.run(command, env=environment, input=stdin, capture_output=True, check=False),
    )
    if result.returncode != 0:
        sys.stderr.write(result.stderr.decode(errors="replace"))
        raise SystemExit("deploy: " + " ".join(command) + " failed.")


def mtools_read(identifier: str, offset: int, path: str) -> bytes | None:
    """One file off a FAT volume, or None if it is not there."""
    environment = dict(os.environ)
    environment["MTOOLS_SKIP_CHECK"] = "1"
    command = ["sudo", "mtype", "-i", f"{raw(identifier)}@@{offset:d}", path]
    result = on_disk(
        identifier,
        lambda: subprocess.run(command, env=environment, capture_output=True, check=False),
    )
    return result.stdout if result.returncode == 0 else None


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
    parser.add_argument("--command-line", default="", help="the kernel command line, for boot-args")
    parser.add_argument("--yes", action="store_true", help="do not ask before writing")
    parser.add_argument("--no-build", action="store_true", help="use what is in the build directory as it stands")
    options = parser.parse_args()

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
    if not options.no_build:
        prepare(directory, options.mode, options.architecture, IMAGE)

    image = os.path.join(directory, IMAGE)
    if not os.path.exists(image):
        raise SystemExit(f"deploy: {image} is missing; build it, or drop --no-build.")

    info = chosen(options.disk)
    identifier = info["DeviceIdentifier"]
    esp = partition(directory, "esp")

    if options.action == "write":
        confirm(info, f"overwrite the whole disk with {IMAGE}", options.yes)
        quiesce(identifier)
        size = os.path.getsize(image)
        copy_region(image, 0, raw(identifier), 0, size - size % (1024 * 1024))
        subprocess.run(["sync"], check=False)
        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        print("deploy: written and ejected.")
        return 0

    if options.action == "update":
        # No confirmation: this writes three files onto the partition holding the same three, and
        # the volumes are not touched.
        for image_path, source in ESP_FILES:
            local = os.path.join(directory, source)
            if not os.path.exists(local):
                raise SystemExit(f"deploy: {local} is missing.")

            with open(local, "rb") as handle:
                mtools(identifier, esp["offset"], "mcopy", "-o", "-", image_path, stdin=handle.read())
            print(f"deploy: {image_path}")

        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        print("deploy: the loader, the kernel and the boot archive are this build's.")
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
        text = mtools_read(identifier, esp["offset"], BOOT_LOG_PATH)
        subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
        if text is None:
            raise SystemExit("deploy: the stick holds no boot log; it is written by the loader as it starts.")

        sys.stdout.write(text.decode("ascii", "replace"))
        return 0

    line = options.command_line
    mtools(identifier, esp["offset"], "mcopy", "-o", "-", COMMAND_LINE_PATH, stdin=(line + "\n").encode())
    subprocess.run(["diskutil", "eject", "/dev/" + identifier], check=False)
    print(f"deploy: the kernel command line is now {line!r}. See library/commandline.md.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
