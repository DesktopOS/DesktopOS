#!/usr/bin/env python3
"""Write a UTM virtual machine that boots DesktopOS on the arm64 virt board: a .utm bundle UTM opens with a double
click, holding config.plist and, in Data/, the kernel, the boot archive and the two disks: the system disk, which a
release replaces, and the user disk, which holds the data volume and is kept.

    tools/utm_bundle.py --output DesktopOS.utm --kernel Kernel.img --initrd Boot.img \\
        --system-disk System.qcow2 --user-disk User.qcow2

The configuration is UTM's QEMU backend at configuration version 4, the format of UTM 5.0, in the keys and values its
Configuration/UTMQemuConfiguration*.swift read. Its devices are the build's virtio device set (qemu-command-disk.txt):
the transport is virtio-mmio throughout, display included, so nothing needs message interrupts, which QEMU's virt
board offers PCI devices under HVF only through a GICv2m frame UTM's machine options do not ask for. UTM adds a device
for each drive with an interface, display and network adapter, so the disks are given no interface and their devices,
the keyboard, the tablet and the entropy device are additional arguments. USB is off, so UTM adds no USB tablet. The
sound device is UTM's, on virtio-mmio too, with one stream for playback.

The display is the plain virtio GPU; the guest draws its desktop with the CPU. Venus on a Mac is the development
runtime's (tools/utm/README.md), which runs UTM's QEMU without UTM.app.

On 2026-12-05 UTM 5.0.8's QEMU, on an Apple M4 with macOS 27.2, booted a bundle to the desktop given the arguments UTM
makes of its configuration (Configuration/UTMQemuConfiguration+Arguments.swift at v5.0.8), with user networking in place
of the shared network's vmnet, which needs UTM's entitlement. The display was 2560x1600, and the desktop a 1280x800
screen at twice the scale. UTM.app itself has not yet opened one, so how its window shows that is untried."""

from __future__ import annotations

import argparse
import os
import plistlib
import shutil
import sys
import uuid

# The files in the bundle's Data directory.
KERNEL = "Kernel.img"
INITRD = "Boot.img"
SYSTEM_DISK = "System.qcow2"
USER_DISK = "User.qcow2"

# The configuration version UTM 5.0 writes and reads (UTMQemuConfiguration's currentVersion and oldestVersion).
CONFIGURATION_VERSION = 4

# What the machine is given, as the build's own virt board command gives it.
DEFAULT_MEMORY = 4096
DEFAULT_PROCESSORS = 4

# The display's size in pixels, which with UTM's Retina mode (NativeResolution) is a window of half as many points
# on a Mac's Retina screen, so that each of the guest's pixels is one of the screen's.
DISPLAY_SIZE = (2560, 1600)

# A locally administered unicast address, so it is no manufacturer's; the same in every bundle, which matters only to
# two copies of one machine on a bridged network, and UTM's shared network is not one.
MAC_ADDRESS = "56:44:54:4f:50:00"


def drive_identifier(name: str, role: str) -> str:
    """The identifier UTM names a drive by (drive<identifier> in QEMU's arguments), the same for every bundle of one
    name, as an archive of the bundle is the same from one packaging to the next."""
    return str(uuid.uuid5(uuid.NAMESPACE_URL, f"desktopos:utm:{name}:{role}")).upper()


def configuration(name: str, memory: int = DEFAULT_MEMORY, processors: int = DEFAULT_PROCESSORS) -> dict:
    """The bundle's config.plist, as a dictionary, for a machine named `name`."""
    system = drive_identifier(name, "system")
    user = drive_identifier(name, "user")
    return {
        "Backend": "QEMU",
        "ConfigurationVersion": CONFIGURATION_VERSION,
        "Information": {
            "Name": name,
            "IconCustom": False,
            "UUID": str(uuid.uuid5(uuid.NAMESPACE_URL, f"desktopos:utm:{name}")).upper(),
        },
        "System": {
            "Architecture": "aarch64",
            "Target": "virt",
            # With the hypervisor, UTM gives the default processor as the host's.
            "CPU": "default",
            "CPUFlagsAdd": [],
            "CPUFlagsRemove": [],
            "CPUCount": processors,
            "ForceMulticore": False,
            "MemorySize": memory,
            "JITCacheSize": 0,
        },
        "QEMU": {
            "DebugLog": False,
            # The kernel takes the devicetree QEMU builds; there is no firmware between them.
            "UEFIBoot": False,
            # UTM's entropy device is on PCI; the virtio-mmio one is among the additional arguments.
            "RNGDevice": False,
            "BalloonDevice": False,
            "TPMDevice": False,
            "Hypervisor": True,
            "TSO": False,
            "RTCLocalTime": False,
            "PS2Controller": False,
            "AdditionalArguments": [
                "-global",
                "virtio-mmio.force-legacy=false",
                "-device",
                "virtio-rng-device",
                "-device",
                f"virtio-blk-device,drive=drive{system}",
                "-device",
                f"virtio-blk-device,drive=drive{user}",
                "-device",
                "virtio-keyboard-device",
                "-device",
                "virtio-tablet-device",
                # UTM's display device takes no properties of its own, so its size is the device type's default.
                "-global",
                f"virtio-gpu-device.xres={DISPLAY_SIZE[0]}",
                "-global",
                f"virtio-gpu-device.yres={DISPLAY_SIZE[1]}",
                # One stream, for playback: the guest records nothing, so the Mac is not asked for its microphone.
                "-global",
                "virtio-sound-device.streams=1",
            ],
        },
        "Input": {"UsbBusSupport": "Disabled", "UsbSharing": False, "MaximumUsbShare": 3},
        "Sharing": {"DirectoryShareMode": "None", "DirectoryShareReadOnly": False, "ClipboardSharing": False},
        "Display": [
            {
                "Hardware": "virtio-gpu-device",
                "DynamicResolution": False,
                "UpscalingFilter": "Linear",
                "DownscalingFilter": "Linear",
                "NativeResolution": True,
            }
        ],
        # UTM reads an interface for every drive, though it attaches only disks and CDs by theirs: without one it
        # refuses the whole configuration as one it cannot import.
        "Drive": [
            {
                "ImageName": KERNEL,
                "ImageType": "LinuxKernel",
                "Interface": "None",
                "Identifier": drive_identifier(name, "kernel"),
                "ReadOnly": True,
            },
            {
                "ImageName": INITRD,
                "ImageType": "LinuxInitrd",
                "Interface": "None",
                "Identifier": drive_identifier(name, "initrd"),
                "ReadOnly": True,
            },
            {
                "ImageName": SYSTEM_DISK,
                "ImageType": "Disk",
                "Interface": "None",
                "InterfaceVersion": 1,
                "Identifier": system,
                "ReadOnly": False,
            },
            {
                "ImageName": USER_DISK,
                "ImageType": "Disk",
                "Interface": "None",
                "InterfaceVersion": 1,
                "Identifier": user,
                "ReadOnly": False,
            },
        ],
        "Network": [
            {
                "Mode": "Shared",
                "Hardware": "virtio-net-device",
                "MacAddress": MAC_ADDRESS,
                "IsolateFromHost": False,
                "PortForward": [],
            }
        ],
        "Serial": [],
        # UTM gives the device its audio backend, which plays through the Mac's output.
        "Sound": [{"Hardware": "virtio-sound-device"}],
    }


def plist(name: str, memory: int = DEFAULT_MEMORY, processors: int = DEFAULT_PROCESSORS) -> bytes:
    """config.plist's bytes: XML, as UTM writes it, with keys in a fixed order."""
    return plistlib.dumps(configuration(name, memory, processors), fmt=plistlib.FMT_XML, sort_keys=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--output", required=True, help="the bundle to write, a directory ending in .utm")
    parser.add_argument("--name", default="DesktopOS", help="the machine's name in UTM (default: %(default)s)")
    parser.add_argument("--kernel", required=True, help="the kernel image, Kernel.img")
    parser.add_argument("--initrd", required=True, help="the boot archive, Boot.img")
    parser.add_argument("--system-disk", required=True, help="the system disk, a qcow2 image of System.disk")
    parser.add_argument("--user-disk", required=True, help="the user disk, a qcow2 image of User.disk")
    parser.add_argument("--memory", type=int, default=DEFAULT_MEMORY, help="MiB (default: %(default)s)")
    parser.add_argument("--processors", type=int, default=DEFAULT_PROCESSORS, help="(default: %(default)s)")
    options = parser.parse_args()

    if not options.output.endswith(".utm"):
        parser.error("--output must end in .utm, which is how UTM knows a bundle")
    if os.path.exists(options.output):
        raise SystemExit(f"utm_bundle: {options.output} exists; remove it first.")

    data = os.path.join(options.output, "Data")
    os.makedirs(data)
    with open(os.path.join(options.output, "config.plist"), "wb") as writer:
        writer.write(plist(options.name, options.memory, options.processors))
    for source, name in (
        (options.kernel, KERNEL),
        (options.initrd, INITRD),
        (options.system_disk, SYSTEM_DISK),
        (options.user_disk, USER_DISK),
    ):
        shutil.copyfile(source, os.path.join(data, name))
    return 0


if __name__ == "__main__":
    sys.exit(main())
