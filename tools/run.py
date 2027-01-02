#!/usr/bin/env python3
"""Build and boot DesktopOS under QEMU.
Builds in build/<arch>, stages the mode's media in out/<arch>/<mode>, and boots them there with the QEMU arguments the
build wrote; see building.md#the-build-directories. --fresh starts from a new data volume.
--headless captures the debug console and exits according to test results.
--command-line sets boot arguments for this run; see library/commandline.md.
--tests runs only the named suites of the test build; see apps/testsuite/README.md.
--hardware uses SATA disks, PS/2 or USB input, and a UEFI framebuffer display on x86_64 or the panel with --mac.
--mac boots the ARM build on a stand-in for a MacBook Pro with an M1 Pro; see tools/macmodel/README.md.
--relative-pointer replaces a tablet with a relative mouse for pointer-capturing games.
--audio attaches sound; see drivers/audio.md for playback and host backends.
--usb adds an unattached drive and monitor support for manual hotplug.
--tpm attaches a TPM 2.0 through swtpm, and --tpm crb one on the other interface; see drivers/tpm.md.
--memory gives this run a different amount of RAM than the build configured.
--usb-image boots everything off one USB stick, the way a physical machine does.
--disk boots everything off one virtio disk, the way a virtual machine is given it, kept between runs.
--ram-disk boots with the system and data volumes as RAM disks the boot loader placed in memory.
--network boots the same RAM disks over QEMU's own DHCP and TFTP server, as tools/netboot.py does a PC.
--graphics vulkan gives the guest a Venus GPU: QEMU's own on Linux, and on macOS the UTM machine's.
--no-build boots what out/<arch>/<mode> already holds, with nothing built and no build/ needed."""

from __future__ import annotations

import argparse
import atexit
import base64
import contextlib
import errno
import fcntl
import functools
import getpass
import gzip
import http.server
import json
import os
import random
import re
import selectors
import shutil
import signal
import socket
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
from collections.abc import Callable
from contextlib import nullcontext, suppress
from pathlib import Path
from typing import ClassVar

import buildlock
import compilercache
import gpt
import hosttools
import linux_runtime
import macmodel
import mkfatimage
import neighbor
import netboot
import sshlogin
import utm_runtime
from layout import ARCHITECTURES, MODES, ROOT, build_directory, output_directory, sdk_directory, target

# Wait for the test suite, whole or as --tests chose it, or the desktop shell's first presented frame.
SUCCESS = {
    "test": re.compile(r"All (?:selected )?system tests passed\."),
    "production": re.compile(r"Desktop shell is ready\."),
}

# Signs of failure in either build: a suite that failed, a --tests name that matched no suite that ran, a program the
# loader could not start, a panic, or a CPU that cannot run the target instruction set.
# "which the machine cannot run without" is the Loader's and the kernel's line when an essential service ends and they
# restart the machine, which a run otherwise sees only as the console stopping.
# "after it settled" is desktopfs writing over a block a commit may have published, which leaves a checkpoint naming
# contents the block no longer holds; nothing a test does should cause it. See
# services/storage.md#transactions-and-free-space.
FAILURE = re.compile(
    r"failed with \d+ failed check|matched no test that ran|could not be started|KERNEL PANIC:"
    r"|has encountered a problem|CPU requires x86-64-v3|which the machine cannot run without"
    r"|written in place after it settled|The Mac model's watchdog expired"
)

# How long to keep reading after a failure matches. A panic prints its reason first, then processor snapshots and a
# stack trace.
FAILURE_DRAIN_SECONDS = 3.0

# The --usb monitor port. One per mode and architecture, since each has its own media and can run at once.
MONITOR_PORTS = {
    ("test", "x86_64"): 4444,
    ("production", "x86_64"): 4445,
    ("test", "aarch64"): 4446,
    ("production", "aarch64"): 4447,
}

# The first port of the VNC server that stands in for a window, which QEMU counts displays from.
VNC_PORT = 5900

# The byte offset of the boot disk's FAT partition, which mtools needs to reach files inside it. tools/mkfatimage.py's
# default, which meson.build does not override.
BOOT_PARTITION_OFFSET = 1024 * 1024

# Where the EFI loader reads the kernel command line on the boot volume. See kernel/machine/efi/loader.cpp.
COMMAND_LINE_PATH = "::/EFI/BOOT/CommandLine.txt"


# Lines the guest prints to request something only the emulator can do, in the order it prints them. Each is matched
# once, and `provoke` below handles it.
MARKERS = (
    "USB-HOTPLUG remove-root",
    "USB-HOTPLUG add-nested",
    "USB-HOTPLUG remove-nested",
    "USB-HOTPLUG reinsert-nested",
    "USB-HOTPLUG complete",
    "ACPI-EVENT power-button",
)

# The lines asking for QEMU's USB network adapter to be plugged in and taken away again, which useUsbEthernet waits on.
# Matched in order, apart from MARKERS, since a run reaches them only if it reaches that test.
USB_NETWORK_MARKERS = ("USB-NET plug", "USB-NET unplug")

# The line with which useMacSpeakers asks for the Mac model's speakers to measure nothing from then on.
BREAK_SPEAKERS_MARKER = "MAC-SPEAKERS break"

# What is done, once, when a line the suite prints asks for it. Filled in by a run whose machine has what it needs.
console_requests: dict[str, Callable[[], object]] = {}

# The line saying the guest is about to stop itself. Unlike the markers above, which are matched in order because each
# depends on the previous, this needs no action and its predecessors do not occur on every machine (the ACPI button is
# x86-64 only), so it is matched separately.
STOP_MARKER = "POWER-STOP requested"

# The line saying the guest is about to suspend itself to RAM. Matched separately for the same reason as the stop
# marker: the suspend is only tested on x86-64. It only makes sure QMP is connected: from then on, every time QEMU
# reports the guest asleep, which the power button marker above also causes, the harness waits SUSPEND_WAKE_SECONDS
# and wakes it, as a power button or the lid would.
SUSPEND_MARKER = "SUSPEND requested"
SUSPEND_WAKE_SECONDS = 1.0

# The line the kernel of a test build prints each time it suspends the machine to idle, as it does with `sleep=idle` on
# the command line. QEMU raises no event for that, since the guest's processors only wait, so the harness wakes it from
# this line instead, SUSPEND_WAKE_SECONDS later, with the ACPI power button, as a person would. See kernel/suspend.md.
FREEZE_MARKER = "FREEZE entered"

# The `reason` QEMU reports when the guest stops, per --power.
#
# QEMU runs with -no-reboot -no-shutdown, so a stopping guest does not end QEMU: it raises an event and the VM pauses.
# Checking the event is stronger than checking that QEMU exited, since the reason says the guest did it and which way;
# with -no-reboot a guest reset arrives as SHUTDOWN rather than RESET, so the event name alone would not tell.
GUEST_STOP_REASONS = {"off": "guest-shutdown", "restart": "guest-reset", "none": ""}

# How long to wait for that event after the suite passes. The shutdown ends every program and flushes every volume
# first, so it takes a moment.
GUEST_STOP_SECONDS = 30.0

# The hardware watchdog's timeout for a --lockup run, the shortest the kernel takes, and how long after the panic the
# harness waits for it to reset the machine: the timeout, counted from a pet that can have come a little before the
# panic, and margin. See kernel/watchdog.md.
LOCKUP_WATCHDOG_SECONDS = 45
LOCKUP_RESET_SECONDS = 75.0

# How long after the panic the harness waits for the kernel to restart the machine itself, once it has written the
# panic's text to firmware variables, which under TCG takes a few seconds.
LOCKUP_RESTART_SECONDS = 30.0

# The line the suite prints before it hangs a processor for --lockup, from which the harness watches QMP for a reset
# that comes before the kernel reports the lockup.
LOCKUP_MARKER = "LOCKUP requested"

# What QEMU's monitor is told at that line for --lockup check: a machine check exception for processor 1 alone, with an
# error in its bank 4, as AMD's processors raise it; QEMU refuses to raise it on every processor, as Intel's do, for the
# AMD model the test machine has (meson.build's qemu_cpu). The arguments after the bank are the bank's
# status (valid, uncorrected, enabled, its address and misc valid, the processor's context corrupt, and the error code
# for an internal timer, which is what a processor that stops retiring instructions logs), the global status (an
# exception in progress), the address and misc. QEMU refuses it unless the kernel has turned the bank's reporting on,
# and resets the machine unless the exception is on.
MACHINE_CHECK = "mce 1 4 0xbe00000000000400 0x4 0x12345000 0x86"

# How long a headless run waits by default for the suite to pass or the shell to be ready, counted from starting QEMU,
# so the boot and every test share it. Where QEMU translates the guest's instructions (TCG) rather than running them on
# the host's processor, as for an x86-64 guest on Apple silicon, the whole suite takes about twice as long, so it waits
# twice as long.
TIMEOUT_SECONDS = 600.0
EMULATED_TIMEOUT_SECONDS = 1200.0


class Qmp:
    def __init__(self, path: str, deadline: float):
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        while True:
            try:
                self.socket.connect(path)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if time.monotonic() >= deadline:
                    raise TimeoutError("QMP did not create its control socket") from None
                time.sleep(0.01)
        self.stream = self.socket.makefile("rwb", buffering=0)
        self.deadline = deadline
        self.events: list[dict] = []
        self.receive()
        self.serial = 0
        self.execute("qmp_capabilities")

    def close(self) -> None:
        self.stream.close()
        self.socket.close()

    def receive(self) -> dict:
        line = self.stream.readline()
        if not line:
            raise ConnectionError("QMP closed its control socket")
        return json.loads(line)

    def execute(self, command: str, arguments: dict | None = None) -> object:
        self.serial += 1
        message = {"execute": command, "id": self.serial}
        if arguments:
            message["arguments"] = arguments
        self.stream.write(json.dumps(message).encode("utf-8") + b"\n")
        while True:
            response = self.receive()
            if "event" in response:
                # Kept rather than dropped. Unplugging is asynchronous, and its completion event can arrive while a
                # later command is waiting for its reply.
                self.events.append(response)
                continue
            if response.get("id") != self.serial:
                continue
            if "error" in response:
                raise RuntimeError("QMP " + command + " failed: " + response["error"]["desc"])
            return response.get("return")

    def screendump(self, path: str) -> None:
        """A PPM of the guest's display, the only way to read a console made of pixels. QEMU writes the file itself, so
        this waits for the command to complete rather than for the file.
        """
        self.execute("screendump", {"filename": path})

    def unplug(self, identifier: str) -> None:
        """Removes a device and waits for QEMU to finish releasing it.

        device_del only requests removal. The device is unrealized later, and its drive stays claimed until then, so
        plugging the same drive into a new device without waiting fails with a permission conflict.
        """
        self.execute("device_del", {"id": identifier})
        while True:
            for index, event in enumerate(self.events):
                if event.get("event") == "DEVICE_DELETED" and (event.get("data", {}).get("device") == identifier):
                    del self.events[index]
                    return

            if time.monotonic() >= self.deadline:
                raise TimeoutError("QEMU did not finish removing " + identifier)

            response = self.receive()
            if "event" in response:
                self.events.append(response)


def collect_events(qmp: Qmp) -> None:
    """Reads every QMP event already sent, without waiting.

    Does not block, since the caller is also reading the guest's console, and blocking would lose the lines explaining
    why a stop or a wake did not happen.
    """
    qmp.socket.settimeout(0.0)
    try:
        while True:
            try:
                response = qmp.receive()
            except (BlockingIOError, TimeoutError, OSError):
                break
            if "event" in response:
                qmp.events.append(response)
    finally:
        qmp.socket.settimeout(None)


def guest_stopped(qmp: Qmp, reason: str) -> bool:
    """Whether the guest has reported stopping itself, without waiting.

    `data.guest` distinguishes a guest reaching \\_S5 or PSCI SYSTEM_OFF from a stop requested by anything else, and
    `data.reason` says which it did. Already-collected events are searched too, since QMP events can arrive while any
    command waits for its reply.
    """
    collect_events(qmp)
    return any(
        held.get("event") in ("SHUTDOWN", "RESET")
        and held.get("data", {}).get("guest")
        and held.get("data", {}).get("reason") == reason
        for held in qmp.events
    )


def boot_again(qmp: Qmp) -> None:
    """Starts the guest again after it reset itself, keeping its memory as a warm reset on a real machine does.

    -no-reboot turned the guest's reset into a stop, which left the machine paused, so whatever prepares the next boot
    can run first. QEMU decides between resetting and stopping when the reset is requested, so the reboot action is set
    to reset for this one request and then back. The machine is only started again once QEMU has reset it, which it
    does on its own loop after the command is answered.
    """
    qmp.events.clear()
    qmp.execute("set-action", {"reboot": "reset"})
    qmp.execute("system_reset")
    qmp.execute("set-action", {"reboot": "shutdown"})
    limit = time.monotonic() + 10.0
    while not any(held.get("event") == "RESET" for held in qmp.events):
        if time.monotonic() >= limit:
            raise TimeoutError("QEMU did not reset the machine")
        time.sleep(0.01)
        collect_events(qmp)
    qmp.events.clear()
    qmp.execute("cont")


def guest_suspends(qmp: Qmp) -> int:
    """How many times QEMU has reported the guest asleep, without waiting. QEMU raises SUSPEND when the guest's write to
    its PM1 control register enters S3, and the guest's processors stop until system_wakeup."""
    collect_events(qmp)
    return sum(1 for held in qmp.events if held.get("event") == "SUSPEND")


def provoke(qmp: Qmp, marker: str) -> None:
    if marker == MARKERS[5]:
        # The ACPI power button, the one event a q35 guest can receive without attaching hardware. QEMU raises the fixed
        # event and keeps running; the guest suspends, and the loop below wakes it.
        qmp.execute("system_powerdown")
    elif marker == MARKERS[0]:
        qmp.unplug("usb-root")
    elif marker == MARKERS[1]:
        qmp.execute(
            "device_add",
            {"driver": "usb-hub", "id": "usb-hub", "bus": "xhci2.0", "port": "2"},
        )
        qmp.execute(
            "device_add",
            {
                "driver": "usb-storage",
                "id": "usb-hot",
                "drive": "usbtest",
                "bus": "xhci2.0",
                "port": "2.1",
            },
        )
    elif marker == MARKERS[2]:
        qmp.unplug("usb-hot")
    elif marker == USB_NETWORK_MARKERS[0]:
        qmp.execute(
            "device_add",
            {
                "driver": "usb-net",
                "id": "usb-net",
                "netdev": "usbnet0",
                "mac": USB_NETWORK_ADDRESS,
                "bus": "xhci2.0",
                "port": "1",
            },
        )
    elif marker == USB_NETWORK_MARKERS[1]:
        qmp.unplug("usb-net")
    elif marker == MARKERS[3]:
        qmp.execute(
            "device_add",
            {
                "driver": "usb-storage",
                "id": "usb-hot",
                "drive": "usbtest",
                "bus": "xhci2.0",
                "port": "2.1",
            },
        )


def usb_arguments(directory: str, port: int) -> list[str]:
    """The drive to plug in manually, and the monitor to plug it in with.

    The image is a pair of block nodes rather than a shorter -drive: a -drive is released with the device using it, so
    the second time the stick is plugged in there would be no drive of that name. A node persists regardless.
    """
    return [
        "-blockdev",
        "driver=file,node-name=usbfile,filename=" + os.path.join(directory, "UsbTest.img"),
        "-blockdev",
        "driver=raw,node-name=usbstick,file=usbfile",
        "-monitor",
        "tcp:127.0.0.1:" + str(port) + ",server=on,wait=off",
    ]


def announce(port: int) -> None:
    """Print where the monitor is and what to type, since neither is discoverable."""
    print(
        "The QEMU monitor is on 127.0.0.1:" + str(port) + ", which `nc 127.0.0.1 " + str(port) + "` opens.\n"
        "\n"
        "    device_add usb-storage,id=stick,bus=xhci.0,port=1,drive=usbstick\n"
        "    device_del stick\n"
        "\n"
        "put the drive on the first root port and take it off again. The shell gains /Volumes/USBTEST\n"
        "and loses it, under a fresh name each time it goes back in, since a stick that has been out\n"
        "is a different volume. `info usb` says what is attached. To go behind a hub, device_add\n"
        "usb-hub,id=hub,bus=xhci.0,port=2 first, and port=2.1 is then the port behind it.",
        file=sys.stderr,
    )


def configure(directory: str, architecture: str) -> None:
    command = [
        "meson",
        "setup",
        directory,
        "--cross-file",
        os.path.join(ROOT, "cross", architecture + "-elf.ini"),
    ]
    command += compilercache.meson_arguments(os.path.join(ROOT, "build", "toolchain", "install", "bin"))

    # llvm-libc's header generator needs PyYAML and the RPC step needs pycapnp, neither in a system Python. The in-tree
    # virtualenv has them, and a directory configured without it fails during the first build rather than at configure
    # time.
    interpreter = os.path.join(ROOT, ".venv", "bin", "python3")
    if os.path.exists(interpreter):
        command += ["-Dhdrgen_python=" + interpreter, "-Drpc_python=" + interpreter]

    subprocess.run(command, cwd=ROOT, check=True)


def configured_trace(directory: str) -> str:
    options = os.path.join(directory, "meson-info", "intro-buildoptions.json")
    with open(options, encoding="utf-8") as source:
        for option in json.load(source):
            if option["name"] == "trace_categories":
                return str(option["value"])

    return ""


# The other boot media, by the file a run boots, and the target that builds and stages each. Desktop.usb, RamDisk.disk
# and Netboot are the PC's, and RamDisk.img the ARM boards'.
MEDIUM_TARGETS = {
    "Desktop.usb": "usb",
    "RamDisk.disk": "ramdisk",
    "RamDisk.img": "ramdisk",
    "Netboot": "netboot",
    "System.disk": "disk",
}

# The disk --disk gives the machine beside System.disk, which holds the data volume alone and is kept between runs.
USER_DISK = "User.disk"

# How large --disk makes the user disk by default: a virtual disk of this size, the data volume taking all of it but
# the partition table (services/storage.md#a-first-boot). The file is sparse, so it takes only what the guest writes.
DEFAULT_DISK_SIZE = "8G"


def parse_size(text: str) -> int:
    """Bytes from a size in QEMU's notation: a number, with K, M, G or T for binary multiples."""
    match = re.fullmatch(r"(\d+)([KMGT]?)", text.strip().upper())
    if not match:
        raise argparse.ArgumentTypeError(f"{text!r} is not a size such as 8G or 512M")
    return int(match.group(1)) << (10 * " KMGT".index(match.group(2) or " "))


def prepare(
    mode: str, architecture: str, medium: str = "Boot.disk", fresh: bool = False, variables: bool = False
) -> str:
    """Builds the mode's media, and `medium` if it is not among them, stages them in out/<arch>/<mode>, and returns
    that directory. `fresh` stages a new data volume and user disk in place of those earlier runs wrote to, and
    `variables` a new store for the firmware's variables."""
    directory = build_directory(architecture)
    output = output_directory(architecture, mode)
    with buildlock.locked(directory):
        # A setup that failed, such as for a missing host tool, leaves meson-info without its options, and is run again.
        if not os.path.exists(os.path.join(directory, "meson-info", "intro-buildoptions.json")):
            configure(directory, architecture)

        # Clear persistent build tracing so this run's command line controls the mask.
        # See library/commandline.md.
        if configured_trace(directory):
            subprocess.run(["meson", "configure", directory, "-Dtrace_categories="], cwd=ROOT, check=True)

        # The SDK is written beside the build rather than in it, so a removed out/ leaves the build thinking it is
        # current until the stamp standing for it goes too.
        if not os.path.exists(os.path.join(sdk_directory(architecture), "share", "desktop-sdk.json")):
            with suppress(FileNotFoundError):
                os.remove(os.path.join(directory, "sdk.stamp"))

        # The suite plugs in a drive it expects to find as the build made it, and the data volume starts over when asked
        # to. Staging copies each again.
        removed = (["UsbTest.img"] if mode == "test" else []) + (["Data.img", USER_DISK] if fresh else [])
        if variables:
            removed.append("Uefi-vars.fd")
        for name in removed:
            with suppress(FileNotFoundError):
                os.remove(os.path.join(output, name))
        if fresh:
            shutil.rmtree(os.path.join(output, TPM_STATE), ignore_errors=True)

        targets = [target(mode, "system")]
        if medium in MEDIUM_TARGETS:
            # Not built by default, since each contains the same bytes as the media beside it.
            targets.append(target(mode, MEDIUM_TARGETS[medium]))
        subprocess.run(["ninja", "-C", directory, *targets], check=True)
    return output


# The most of a command line a machine keeps, in bytes: kCommandLineCapacity (common-include/desktop/command_line.h)
# without the terminator. The kernel and the PC's loader both drop the rest without saying so.
COMMAND_LINE_CAPACITY = 4095


def check_command_line(line: str) -> None:
    """Refuses a command line the machine would cut short. The options a run adds come after --tests, so a long list of
    tests would otherwise boot without the suite's network servers and fail in ways that point elsewhere."""
    encoded = line.encode("utf-8")
    if len(encoded) > COMMAND_LINE_CAPACITY:
        lost = encoded[COMMAND_LINE_CAPACITY:].decode("utf-8", errors="replace")
        raise SystemExit(
            f"The boot command line is {len(encoded)} bytes, and the machine keeps the first {COMMAND_LINE_CAPACITY}, "
            f"losing: {lost}\nName fewer tests, or a shorter --command-line, and run the rest separately."
        )


def set_command_line(directory: str, command: list[str], line: str, medium: str = "Boot.disk") -> None:
    """Boot this run with `line` on the kernel command line.

    Neither machine needs a rebuild, and they receive it differently. The virt board, given its kernel directly, gets it
    from QEMU, which writes it to /chosen/bootargs in the devicetree it builds. A machine that boots through firmware
    has no such channel, since UEFI firmware boots a file rather than a command, so the line is written to a file on the
    EFI system partition of the boot disk.

    Written on every run, even when empty. The build does not know the image was modified, so a line left by an earlier
    run would silently apply again, and the first symptom of a run still tracing unintentionally is a test timeout.

    A line longer than the machine keeps is refused (check_command_line).
    """
    check_command_line(line)
    if "-kernel" in command:
        command += ["-append", line]
        return

    # A network boot reads the same file from the server's directory: QEMU's own, not the Netboot directory
    # tools/netboot.py serves to a physical PC, which a line meant for this run must never reach.
    if medium == "Netboot":
        stage_qemu_netboot(directory, line)
        return

    disk = os.path.join(directory, medium)
    environment = dict(os.environ)
    # As tools/mkfatimage.py sets it: mtools otherwise rejects an image whose sector count is not a whole number of
    # tracks, which is true of every image with a round byte size.
    environment["MTOOLS_SKIP_CHECK"] = "1"

    result = subprocess.run(
        ["mcopy", "-o", "-i", f"{disk}@@{BOOT_PARTITION_OFFSET:d}", "-", COMMAND_LINE_PATH],
        input=(line + "\n").encode("utf-8"),
        env=environment,
        capture_output=True,
    )
    if result.returncode != 0:
        sys.stderr.write(result.stderr.decode(errors="replace"))
        raise SystemExit("The command line could not be written into " + disk + ".")


def stage_qemu_netboot(directory: str, line: str) -> None:
    """Fill Netboot-QEMU, the directory QEMU's TFTP server serves, from Netboot plus this run's command line.

    Links rather than copies, made again every run: tools/netboot.py stage replaces a changed file rather than
    rewriting it, so a link made before a rebuild would keep the old contents.
    """
    source = os.path.join(directory, "Netboot")
    target = os.path.join(directory, "Netboot-QEMU")
    os.makedirs(target, exist_ok=True)
    for name in os.listdir(target):
        os.remove(os.path.join(target, name))
    for name in os.listdir(source):
        if name != "CommandLine.txt":
            os.link(os.path.join(source, name), os.path.join(target, name))
    with open(os.path.join(target, "CommandLine.txt"), "w", encoding="utf-8") as into:
        into.write(line + "\n")


# Where a machine's TPM keeps its state between runs, beside Data.img: what Lock seals to it is in the data volume's key
# area, so --fresh empties both. See drivers/tpm.md.
TPM_STATE = "tpm"


def start_tpm(output: str, kept: bool) -> str:
    """Starts swtpm, logging to swtpm.log beside run.log, and returns the socket QEMU's TPM connects to. Its state is in
    out/<arch>/<mode>/tpm when `kept`, and otherwise in a directory of this run's, so the TPM starts empty, its
    dictionary-attack counter at zero. It ends with this program, outliving each boot a run makes."""
    swtpm = shutil.which("swtpm")
    if not swtpm:
        raise SystemExit("--tpm needs swtpm. Install it with:  " + hosttools.install("swtpm", "swtpm swtpm-tools"))

    # Somewhere short, since macOS limits a socket's path to 104 bytes, which one under out/ can pass.
    private = tempfile.mkdtemp(prefix="desktop-tpm-")
    atexit.register(shutil.rmtree, private, True)
    state = os.path.join(output, TPM_STATE) if kept else os.path.join(private, "state")
    os.makedirs(state, exist_ok=True)
    path = os.path.join(private, "swtpm.sock")
    with open(os.path.join(output, "swtpm.log"), "w") as log:
        process = subprocess.Popen(
            [swtpm, "socket", "--tpm2", "--tpmstate", "dir=" + state, "--ctrl", "type=unixio,path=" + path],
            stdout=log,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
    atexit.register(stop, process)
    deadline = time.monotonic() + 10
    while not os.path.exists(path):
        if process.poll() is not None or time.monotonic() > deadline:
            raise SystemExit("swtpm did not start; see swtpm.log.")
        time.sleep(0.05)
    return path


# The interfaces a machine's TPM can have: the FIFO, as a discrete TPM does, and the Command Response Buffer, as a
# firmware TPM does.
TPM_INTERFACES = ("fifo", "crb")


def add_tpm(command: list[str], architecture: str, path: str, interface: str) -> list[str]:
    """The machine with a TPM 2.0 behind swtpm's socket at `path`, on one of TPM_INTERFACES: QEMU's tpm-tis or tpm-crb
    on the PC, which its ACPI tables describe as MSFT0101, and tpm-tis-device on the virt board's platform bus, which
    its device tree describes. The virt board has no CRB. Its TPM's physical presence interface, which nothing here
    uses, is turned off in a QEMU that gives it one: Hypervisor.framework refuses to map its page of RAM, which is
    smaller than its own 16 KB pages."""
    if architecture == "x86_64":
        device = {"fifo": "tpm-tis", "crb": "tpm-crb"}[interface]
    elif interface == "fifo":
        device = "tpm-tis-device"
        properties = subprocess.run(
            [command[0], "-machine", "virt", "-device", device + ",help"], capture_output=True, text=True, check=False
        )
        if "ppi=" in properties.stdout:
            device += ",ppi=off"
    else:
        raise SystemExit("--tpm crb needs the PC, x86_64: the virt board's TPM is on the FIFO interface.")
    memory = command.index("-m")
    return [
        *command[:memory],
        "-chardev",
        "socket,id=tpm,path=" + path,
        "-tpmdev",
        "emulator,id=tpm0,chardev=tpm",
        "-device",
        device + ",tpmdev=tpm0",
        *command[memory:],
    ]


def start_echo_server() -> int:
    """Serves TCP echo on this machine's loopback for the suite's useSockets, and returns the port.

    QEMU's user-mode network delivers a connection the guest makes to 10.0.2.2 to this machine's loopback, so the guest
    reaches the server there. The threads are daemons, so the server ends with this program.
    """
    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen()

    def echo(connection: socket.socket) -> None:
        with connection:
            try:
                while data := connection.recv(65536):
                    connection.sendall(data)
            except OSError:
                pass

    def serve() -> None:
        while True:
            connection, _ = listener.accept()
            threading.Thread(target=echo, args=(connection,), daemon=True).start()

    threading.Thread(target=serve, daemon=True).start()
    return listener.getsockname()[1]


def dns_name(name: str) -> bytes:
    """A name in DNS's wire form, uncompressed."""
    return b"".join(bytes([len(label)]) + label.encode() for label in name.split(".") if label) + b"\0"


def dns_record(name: str, kind: int, ttl: int, data: bytes) -> bytes:
    return dns_name(name) + struct.pack(">HHIH", kind, 1, ttl, len(data)) + data


def dns_reply(query: bytes, counter: list[int]) -> bytes | None:
    """Answers one query from the suite's fixture zone, or None for one too malformed to answer.

    Names live under .test, which RFC 6761 keeps out of the real DNS. host.test has an address of each family;
    alias.test is an alias whose answer carries its target's records, and partial.test one whose answer does not, so
    the resolver has to ask again; v4only.test has no IPv6 address; broken.test fails; many.test has more addresses
    than fit in 512 bytes, though few enough for the 1232 the resolver offers; counted.test answers with a new address
    each time it is asked and a long TTL, and uncached.test the same with a TTL of zero, which shows what the resolver
    keeps. Anything else does not exist. The reverse records of host.test's addresses name it.
    """
    a, aaaa, cname, ptr, soa = 1, 28, 5, 12, 6
    if len(query) < 12:
        return None
    identifier, _, questions = struct.unpack(">HHH", query[:6])
    if questions != 1:
        return None

    labels = []
    at = 12
    while at < len(query) and query[at]:
        length = query[at]
        labels.append(query[at + 1 : at + 1 + length].decode(errors="replace").lower())
        at += 1 + length
    if at + 5 > len(query):
        return None
    question = query[12 : at + 5]
    kind = struct.unpack(">H", query[at + 1 : at + 3])[0]
    name = ".".join(labels)

    host4 = socket.inet_pton(socket.AF_INET, "192.0.2.10")
    host6 = socket.inet_pton(socket.AF_INET6, "2001:db8::10")
    reverse4 = "10.2.0.192.in-addr.arpa"
    reverse6 = ".".join(reversed(host6.hex())) + ".ip6.arpa"

    code = 0
    answers: list[bytes] = []
    authority: list[bytes] = []

    def addresses(owner: str) -> list[bytes]:
        if owner == "host.test":
            if kind == a:
                return [dns_record(owner, a, 300, host4)]
            if kind == aaaa:
                return [dns_record(owner, aaaa, 300, host6)]
        return []

    if name == "host.test":
        answers = addresses(name)
    elif name == "v4only.test":
        if kind == a:
            answers = [dns_record(name, a, 300, socket.inet_pton(socket.AF_INET, "192.0.2.11"))]
    elif name == "alias.test":
        answers = [dns_record(name, cname, 300, dns_name("host.test")), *addresses("host.test")]
    elif name == "partial.test":
        answers = [dns_record(name, cname, 300, dns_name("host.test"))]
    elif name == "many.test":
        if kind == a:
            answers = [dns_record(name, a, 300, bytes([198, 51, 100, index])) for index in range(1, 41)]
    elif name in ("counted.test", "uncached.test"):
        if kind == a:
            counter[0] = counter[0] % 250 + 1
            answers = [dns_record(name, a, 300 if name == "counted.test" else 0, bytes([203, 0, 113, counter[0]]))]
    elif name == "broken.test":
        code = 2
    elif name in (reverse4, reverse6) and kind == ptr:
        answers = [dns_record(name, ptr, 300, dns_name("host.test"))]
    else:
        code = 3

    # A name that does not exist, or has no records of the type asked, says how long that may be remembered.
    if not answers and code in (0, 3):
        zone = dns_name("ns.test") + dns_name("admin.test") + struct.pack(">IIIII", 1, 3600, 600, 86400, 60)
        authority = [dns_record("test", soa, 60, zone)]

    # Too large for 512 bytes: truncated unless the query carried EDNS's record.
    extended = struct.unpack(">H", query[10:12])[0] > 0
    flags = 0x8180 | code
    body = b"".join(answers) + b"".join(authority)
    if not extended and 12 + len(question) + len(body) > 512:
        flags |= 0x0200
        answers, authority, body = [], [], b""
    header = struct.pack(">HHHHHH", identifier, flags, 1, len(answers), len(authority), 0)
    return header + question + body


def has_ipv6_resolver() -> bool:
    """Whether this machine has an IPv6 DNS server. QEMU's user-mode network reads the same file, and its router
    advertisements name a DNS server only when there is one to forward to."""
    try:
        with open("/etc/resolv.conf", encoding="utf-8") as configuration:
            return any(re.match(r"nameserver\s+\S*:", line) for line in configuration)
    except OSError:
        return False


def start_dns_server() -> int:
    """Serves the fixture zone in dns_reply over UDP on this machine's loopback for the suite's useNameResolution, and
    returns the port.

    The guest reaches it at 10.0.2.2, as it does the echo server. The thread is a daemon, so the server ends with this
    program.
    """
    server = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    server.bind(("127.0.0.1", 0))
    counter = [0]

    def serve() -> None:
        while True:
            query, sender = server.recvfrom(4096)
            reply = dns_reply(query, counter)
            if reply:
                server.sendto(reply, sender)

    threading.Thread(target=serve, daemon=True).start()
    return server.getsockname()[1]


def ntp_reply(query: bytes, refuse: bool) -> bytes | None:
    """Answers one SNTP client request with this machine's clock, or with a refusal (a "kiss of death", stratum 0)
    when `refuse` is set. None for anything that is not a client request."""
    if len(query) < 48 or query[0] & 7 != 3:
        return None
    now = time.time() + 2208988800
    stamp = struct.pack(">II", int(now), int((now % 1) * (1 << 32)))
    version = (query[0] >> 3) & 7
    header = struct.pack(
        ">BBBbII4s", (version << 3) | 4, 0 if refuse else 2, query[2], -20, 0, 0, b"RATE" if refuse else b"TEST"
    )
    # Reference, originate (the request's transmit timestamp), receive, transmit.
    return header + stamp + query[40:48] + stamp + stamp


def start_ntp_server(refuse: bool = False) -> int:
    """Serves SNTP over UDP on this machine's loopback for the suite's useClock, and returns the port: this machine's
    time, or a refusal of every request when `refuse` is set.

    The guest reaches it at 10.0.2.2, as it does the echo server. The thread is a daemon, so the server ends with this
    program.
    """
    server = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    server.bind(("127.0.0.1", 0))

    def serve() -> None:
        while True:
            query, sender = server.recvfrom(4096)
            reply = ntp_reply(query, refuse)
            if reply:
                server.sendto(reply, sender)

    threading.Thread(target=serve, daemon=True).start()
    return server.getsockname()[1]


# The SSH fixture's keys, by name, which FixtureHandler serves under /ssh/. Set by start_ssh_server.
ssh_fixture_keys: dict[str, bytes] = {}

# What logs in to the guest when the suite asks, for its useSshServer. Set by add_logins.
login_fixture: sshlogin.Logins | None = None

# The other machine on the guest's link, which FixtureHandler's /neighbor/ask has ask. Set by add_neighbor.
neighbor_fixture: neighbor.Neighbor | None = None

# The SMB fixture's directory, whose plain/changing.txt FixtureHandler's /smb/change rewrites as SMB_FIXTURE_CHANGED
# through Samba, as another machine would change a file on a share, for the suite's useSmbMount. Set by
# start_smb_server.
smb_fixture_directory: str | None = None
SMB_FIXTURE_CHANGED = "after, and longer than before\n"

# What /smb/replace has the SMB fixture's plain/saved.txt hold, in a file of its own renamed over it.
SMB_FIXTURE_SAVED = "saved elsewhere, in a new file longer than the one it replaced\n"

# The build's Netboot directory, which FixtureHandler serves under /install/ for --install's sysinstall --from checks.
install_fixture: str | None = None

# The user name and password the fixture's /login page takes, which the suite's useKeyAgent keeps in the key agent.
FIXTURE_LOGIN = ("suite", "fixture-password")

# What puts a display into each output after the first, or takes it away, by the output's number, which FixtureHandler's
# /display/plug/N and /display/unplug/N call for the suite's useOutputs. Set when --outputs gives a test run more than
# one.
display_fixture: dict[int, Callable[[bool], object]] = {}


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    """The pages the suite's HTTP and HTTPS fixtures serve: /hello, /bytes/N (N bytes of a repeating pattern), /redirect
    (to /hello), /gzip (/hello compressed, with Content-Encoding), /login (needs Basic authentication as FIXTURE_LOGIN),
    POST /echo, /v2/, what the suite put there by PUT, with the type it gave, as a registry of images serves it,
    /ssh/client and /ssh/host.pub, the SSH fixture's keys, /login/key, the key this machine logs in to the guest with,
    POST /login, which logs in as the JSON it is given says and answers with the exit status on a line and then what was
    printed (tools/sshlogin.py), /smb/change and /smb/flip, which change a file on the SMB fixture's plain share,
    /smb/add, which adds one through Samba, /smb/replace, which replaces one with another as an editor saving it does,
    /smb/leave, which adds one named as SmbFs names a file removed while open, as a machine that stopped leaves it,
    /smb/restart, which restarts its server, /smb/connections, how many connections its server has,
    /neighbor/ask/KIND/NAME, the records the guest answers a question with that another machine on its link asks
    (tools/neighbor.py), /display/unplug/N
    and /display/plug/N, which take output N's display away and plug it back in, and for --install, /install/, the build
    as tools/publish.py serves it, and /install/broken/, the same with a manifest naming a kernel that is not the one
    served."""

    protocol_version = "HTTP/1.1"

    # What was put under /v2/, by path: its type and bytes.
    registry: ClassVar[dict[str, tuple[str, bytes]]] = {}

    def reply(self, status: int, body: bytes, headers: dict[str, str] | None = None) -> None:
        self.send_response(status)
        for name, value in (headers or {}).items():
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def do_GET(self) -> None:
        hello = b"hello from the fixture\n"
        if self.path == "/hello":
            self.reply(200, hello, {"Content-Type": "text/plain"})
        elif self.path.startswith("/bytes/") and self.path[7:].isdigit() and int(self.path[7:]) <= 64 << 20:
            count = int(self.path[7:])
            self.reply(200, (bytes(range(256)) * (count // 256 + 1))[:count])
        elif self.path == "/redirect":
            self.reply(302, b"", {"Location": "/hello"})
        elif self.path == "/gzip":
            self.reply(200, gzip.compress(hello, mtime=0), {"Content-Encoding": "gzip"})
        elif self.path == "/login":
            expected = "Basic " + base64.b64encode(":".join(FIXTURE_LOGIN).encode()).decode()
            if self.headers.get("Authorization") == expected:
                self.reply(200, b"logged in\n")
            else:
                self.reply(401, b"who are you?\n", {"WWW-Authenticate": 'Basic realm="fixture"'})
        elif self.path == "/smb/add" and smb_fixture_directory:
            if put_smb_file("elsewhere.txt", "from elsewhere\n"):
                self.reply(200, b"added\n")
            else:
                self.reply(500, b"smbclient could not add the file\n")
        elif self.path == "/smb/replace" and smb_fixture_directory:
            if put_smb_file("saved.new", SMB_FIXTURE_SAVED) and smb_command("rename saved.new saved.txt -f"):
                self.reply(200, b"replaced\n")
            else:
                self.reply(500, b"smbclient could not replace the file\n")
        elif self.path == "/smb/leave" and smb_fixture_directory:
            if put_smb_file(".smbfs-removed-left-1", "left behind\n", "left"):
                self.reply(200, b"left\n")
            else:
                self.reply(500, b"smbclient could not add the file\n")
        elif self.path == "/smb/restart" and smb_fixture_directory:
            if restart_smbd():
                self.reply(200, b"restarted\n")
            else:
                self.reply(500, b"smbd did not start again\n")
        elif self.path == "/smb/connections" and smb_fixture_directory:
            count = smb_connections()
            if count is None:
                self.reply(500, b"lsof could not count the connections\n")
            else:
                self.reply(200, f"{count}\n".encode())
        elif self.path == "/smb/change" and smb_fixture_directory:
            if put_smb_file("changing.txt", SMB_FIXTURE_CHANGED):
                self.reply(200, b"changed\n")
            else:
                self.reply(500, b"smbclient could not change the file\n")
        elif self.path == "/smb/flip" and smb_fixture_directory:
            if put_smb_file("flipping.bin", b"\x22" * SMB_FIXTURE_FLIPPING):
                self.reply(200, b"flipped\n")
            else:
                self.reply(500, b"smbclient could not change the file\n")
        elif self.path.startswith("/neighbor/ask/") and neighbor_fixture:
            kind, _, name = self.path[len("/neighbor/ask/") :].partition("/")
            self.reply(200, "".join(f"{line}\n" for line in neighbor_fixture.ask(kind, name)).encode())
        elif self.path.startswith("/display/") and self.display(self.path[len("/display/") :]):
            pass
        elif self.path == "/login/key" and login_fixture:
            self.reply(200, login_fixture.public_key())
        elif self.path.startswith("/ssh/") and self.path[5:] in ssh_fixture_keys:
            self.reply(200, ssh_fixture_keys[self.path[5:]])
        elif self.path in self.registry:
            kind, body = self.registry[self.path]
            self.reply(200, body, {"Content-Type": kind})
        elif install_fixture and self.path.startswith("/install/"):
            self.install(self.path[len("/install/") :])
        else:
            self.reply(404, b"not found\n")

    do_HEAD = do_GET

    def display(self, path: str) -> bool:
        """Handles /display/unplug/N and /display/plug/N, or says it is neither."""
        action, _, head = path.partition("/")
        if action not in ("plug", "unplug") or not head.isdigit() or int(head) not in display_fixture:
            return False
        try:
            display_fixture[int(head)](action == "plug")
        except OSError as error:
            self.reply(500, f"{error}\n".encode())
            return True
        self.reply(200, f"{action}ged\n".encode())
        return True

    def install(self, path: str) -> None:
        broken, _, name = path.rpartition("/")
        served = {netboot.MANIFEST} | {file for _, file in netboot.install_files(install_fixture)}
        if broken not in ("", "broken") or name not in served:
            self.reply(404, b"not found\n")
            return
        with open(os.path.join(install_fixture, name), "rb") as reading:
            contents = reading.read()
        if broken and name == netboot.MANIFEST:
            contents = re.sub(rb"^(kernel \d+ )\w+", rb"\g<1>" + b"0" * 64, contents, flags=re.MULTILINE)
        self.reply(200, contents)

    def do_POST(self) -> None:
        body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        if self.path == "/login" and login_fixture:
            answer = login_fixture.answer(json.loads(body), self.server.server_address[1])
            self.reply(200, f"{answer['status']}\n{answer['output']}{answer['error']}".encode())
            return
        self.reply(200 if self.path == "/echo" else 404, body)

    def do_PUT(self) -> None:
        body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
        if self.path.startswith("/v2/"):
            self.registry[self.path] = (self.headers.get("Content-Type", "application/octet-stream"), body)
        self.reply(201 if self.path.startswith("/v2/") else 404, b"")

    def log_message(self, format: str, *args) -> None:
        pass


def start_http_server(tls: bool) -> int:
    """Serves FixtureHandler's pages on this machine's loopback for the suite's useTls and useCurl, over TLS with the
    test CA's certificate for 10.0.2.2 when `tls` is set, and returns the port.

    The guest reaches it at 10.0.2.2, as it does the echo server. The thread is a daemon, so the server ends with this
    program.
    """
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    server.daemon_threads = True
    if tls:
        directory = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "apps/testsuite/tls")
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(os.path.join(directory, "server.pem"), os.path.join(directory, "server-key.pem"))
        server.socket = context.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_address[1]


def start_ssh_server() -> str:
    """Serves SSH on this machine's loopback for the suite's useSsh, and returns the command-line options naming it: the
    port, the user it logs in as, and a directory the suite may copy files into. Returns nothing when this machine has
    no sshd, and the suite then skips those checks.

    A thread accepts connections and starts this machine's sshd in inetd mode (-i) on each, so nothing listens once
    this program ends, however it ends. sshd runs as this user, the only one it can then log in as. The host and client
    keys are made for this run and served to the guest by FixtureHandler, so no key that opens this account is kept
    anywhere, and the client key is authorized with `restrict`: commands and SFTP, no terminal or forwarding.
    """
    sshd = "/usr/sbin/sshd" if os.path.exists("/usr/sbin/sshd") else shutil.which("sshd")
    keygen = shutil.which("ssh-keygen")
    if not sshd or not keygen:
        print("No sshd on this machine; the suite's SSH checks will be skipped.", file=sys.stderr)
        return ""

    # Under /tmp rather than the per-user temporary directory, whose path can be long, since the boot command line
    # carries it.
    directory = tempfile.mkdtemp(prefix="dsshd-", dir="/tmp")
    atexit.register(shutil.rmtree, directory, ignore_errors=True)
    files = os.path.join(directory, "files")
    os.mkdir(files)
    for name in ("host", "client"):
        subprocess.run(
            [
                keygen,
                "-q",
                "-t",
                "ed25519",
                "-N",
                "",
                "-C",
                f"desktop-test-{name}",
                "-f",
                os.path.join(directory, name),
            ],
            check=True,
        )
    with open(os.path.join(directory, "client.pub")) as client:
        authorized = "restrict " + client.read()
    with open(os.path.join(directory, "authorized_keys"), "w") as keys:
        keys.write(authorized)
    for name in ("client", "host.pub"):
        with open(os.path.join(directory, name), "rb") as key:
            ssh_fixture_keys[name] = key.read()

    config = os.path.join(directory, "sshd_config")
    with open(config, "w") as out:
        out.write(
            f"HostKey {directory}/host\n"
            f"AuthorizedKeysFile {directory}/authorized_keys\n"
            "PasswordAuthentication no\n"
            "KbdInteractiveAuthentication no\n"
            "UsePAM no\n"
            "StrictModes no\n"
            "Subsystem sftp internal-sftp\n"
        )

    listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 0))
    listener.listen()
    log = os.path.join(directory, "sshd.log")

    def serve() -> None:
        while True:
            connection, _ = listener.accept()
            with connection, open(log, "a") as errors:
                subprocess.Popen([sshd, "-i", "-e", "-f", config], stdin=connection, stdout=connection, stderr=errors)

    threading.Thread(target=serve, daemon=True).start()
    return f"netssh={listener.getsockname()[1]} netsshuser={getpass.getuser()} netsshdir={files}"


def add_logins(command: list[str]) -> list[str]:
    """Has the suite's useSshServer able to have this machine log in to the guest: a port of its loopback that reaches
    the guest's port 22, and keys made for the run. Without this machine's ssh the suite skips that."""
    global login_fixture
    if not sshlogin.Logins.available():
        print("No ssh on this machine; the suite's logins will be skipped.", file=sys.stderr)
        return command
    directory = tempfile.mkdtemp(prefix="dlogin-", dir="/tmp")
    atexit.register(shutil.rmtree, directory, ignore_errors=True)
    port = free_port()
    login_fixture = sshlogin.Logins(directory, port)
    return forward_ports(command, [(port, 22)])


def add_neighbor(command: list[str]) -> list[str]:
    """Puts another machine on the guest's link, which announces the SMB fixture's server as its own. Without QEMU's
    filters the suite skips what needs it."""
    global neighbor_fixture
    if not neighbor.Neighbor.available(command[0]):
        print("This QEMU has no network filters; the suite's checks of local names will be skipped.", file=sys.stderr)
        return command
    directory = tempfile.mkdtemp(prefix="dneighbor-", dir="/tmp")
    atexit.register(shutil.rmtree, directory, ignore_errors=True)
    neighbor_fixture = neighbor.Neighbor(directory, "net0", smb_fixture_server[2] if smb_fixture_server else 445)
    return [*command, *neighbor_fixture.arguments]


# The password the SMB fixture's user logs on with, which the suite's useSmb keeps in the key agent.
SMB_FIXTURE_PASSWORD = "fixture-password"

# The size of the SMB fixture's big.bin: more than three of the reads the suite's smb get makes, and not a whole number
# of them. Its byte n is n % 251, which the suite checks.
SMB_FIXTURE_BIG = 3 * 1024 * 1024 + 12345

# The SMB fixture's flipping.bin: this many bytes of 0x11, which /smb/flip rewrites through Samba as as many of 0x22,
# for the suite to check that what was read ahead of a reader is not read once another client changes the file.
SMB_FIXTURE_FLIPPING = 4 * 1024 * 1024

# The SMB fixture's striding.bin: this many bytes of 0x33, which the suite reads a page of every 1.5 MB, to check that
# the share's volume does not read a reader striding through a file ahead of it (services/files.md#reading-ahead).
SMB_FIXTURE_STRIDING = 32 * 1024 * 1024

# Directories of the SMB fixture with modes that have Samba refuse the suite: one that may be listed and not changed,
# holding kept.txt, and one that may not be listed.
SMB_FIXTURE_REFUSING = {"plain/Locked": 0o555, "plain/Closed": 0o000}

# How the SMB fixture's smbd is started, its program, configuration and port, which /smb/restart starts it with again.
smb_fixture_server: tuple[str, str, int] | None = None

# Keeps the SMB fixture's reaper's pipe open for as long as this program runs; see start_smb_server.
smb_reaper: subprocess.Popen[bytes] | None = None


def start_smb_server() -> str:
    """Serves SMB 3.1.1 on this machine's loopback for the suite's useSmb, with Samba, and returns the command-line
    options naming it: the port and the user, whose password is SMB_FIXTURE_PASSWORD. Returns nothing when this machine
    has no Samba (Homebrew's samba installs its server as samba-dot-org-smbd, beside macOS's own smbd, which is not
    Samba), and the suite then skips those checks.

    Two shares: plain, which signs, holding hello.txt, Folder/nested.txt, big.bin, changing.txt, which /smb/change
    rewrites through Samba, and the directories of SMB_FIXTURE_REFUSING; and secret, which demands encryption, holding
    secret.txt. Signing is mandatory and NTLMv1 and guests are refused, as a Synology's are.

    A reaper started beside smbd kills every process naming this run's directory, smbd and the helpers it starts for
    share listing, which leave its session, once this program's end of a pipe to it closes, however this program ends.
    Samba run from inetd would leave those helpers running."""
    global smb_reaper, smb_fixture_directory, smb_fixture_server
    smbd = hosttools.find("samba-dot-org-smbd" if sys.platform == "darwin" else "smbd")
    pdbedit = hosttools.find("pdbedit")
    if not smbd or not pdbedit:
        print("No Samba on this machine; the suite's SMB checks will be skipped.", file=sys.stderr)
        return ""

    # Under /tmp: Samba's messaging sockets are named under it, and a socket's path may not exceed 104 bytes.
    directory = tempfile.mkdtemp(prefix="dsmb-", dir="/tmp")
    atexit.register(remove_smb_fixture, directory)
    for name in ("private", "lock", "state", "cache", "pid", "log", "plain/Folder", "secret", *SMB_FIXTURE_REFUSING):
        os.makedirs(os.path.join(directory, name))
    with open(os.path.join(directory, "plain", "hello.txt"), "w") as out:
        out.write("hello from samba\n")
    with open(os.path.join(directory, "plain", "Folder", "nested.txt"), "w") as out:
        out.write("nested\n")
    with open(os.path.join(directory, "plain", "big.bin"), "wb") as out:
        out.write(bytes(range(251)) * (SMB_FIXTURE_BIG // 251) + bytes(range(SMB_FIXTURE_BIG % 251)))
    with open(os.path.join(directory, "secret", "secret.txt"), "w") as out:
        out.write("for encrypted eyes only\n")
    with open(os.path.join(directory, "plain", "changing.txt"), "w") as out:
        out.write("before\n")
    with open(os.path.join(directory, "plain", "flipping.bin"), "wb") as out:
        out.write(b"\x11" * SMB_FIXTURE_FLIPPING)
    with open(os.path.join(directory, "plain", "striding.bin"), "wb") as out:
        out.write(b"\x33" * SMB_FIXTURE_STRIDING)
    with open(os.path.join(directory, "plain", "Locked", "kept.txt"), "w") as out:
        out.write("kept\n")
    for name, mode in SMB_FIXTURE_REFUSING.items():
        os.chmod(os.path.join(directory, name), mode)
    smb_fixture_directory = directory

    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    config = os.path.join(directory, "smb.conf")
    with open(config, "w") as out:
        out.write(
            "[global]\n"
            f"  smb ports = {port}\n"
            "  interfaces = 127.0.0.1\n"
            "  bind interfaces only = yes\n"
            "  server min protocol = SMB3_11\n"
            "  server signing = mandatory\n"
            "  ntlm auth = ntlmv2-only\n"
            "  map to guest = never\n"
            # Samba run as this user on macOS cannot store DOS attributes in a new directory's extended attributes,
            # and leaves the directory with no permissions; without them, the read-only attribute is mapped to the
            # owner's write bit.
            "  store dos attributes = no\n"
            "  map readonly = yes\n"
            "  server role = standalone server\n"
            "  disable netbios = yes\n"
            "  load printers = no\n"
            "  printing = bsd\n"
            "  printcap name = /dev/null\n"
            f"  passdb backend = tdbsam:{directory}/private/passdb.tdb\n"
            + "".join(
                f"  {kind} directory = {directory}/{kind}\n" for kind in ("private", "lock", "state", "cache", "pid")
            )
            + f"  ncalrpc dir = {directory}/lock/ncalrpc\n"
            f"  log file = {directory}/log/%m.log\n"
            "[plain]\n"
            f"  path = {directory}/plain\n"
            "  read only = no\n"
            "[secret]\n"
            f"  path = {directory}/secret\n"
            "  read only = no\n"
            "  smb encrypt = required\n"
        )
    user = getpass.getuser()
    subprocess.run(
        [pdbedit, f"--configfile={config}", "-a", "-u", user, "-t"],
        input=f"{SMB_FIXTURE_PASSWORD}\n{SMB_FIXTURE_PASSWORD}\n".encode(),
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=True,
    )

    smb_fixture_server = (smbd, config, port)
    started = launch_smbd()
    smb_reaper = subprocess.Popen(
        [
            sys.executable,
            "-I",
            "-c",
            "import subprocess, sys; sys.stdin.read(); subprocess.run(['pkill', '-f', sys.argv[1]])",
            directory,
        ],
        stdin=subprocess.PIPE,
        start_new_session=True,
    )
    if started:
        return f"netsmb={port} netsmbuser={user}"
    print(f"Samba did not start; see {directory}/log. The suite's SMB checks will be skipped.", file=sys.stderr)
    return ""


def remove_smb_fixture(directory: str) -> None:
    """Removes the SMB fixture's directory, making what its modes keep from being removed removable first."""
    for name in SMB_FIXTURE_REFUSING:
        with contextlib.suppress(OSError):
            os.chmod(os.path.join(directory, name), 0o755)
    shutil.rmtree(directory, ignore_errors=True)


def launch_smbd() -> bool:
    """Starts the SMB fixture's smbd in a session of its own, which start_smb_server described in smb_fixture_server,
    and returns whether it listened within ten seconds."""
    assert smb_fixture_server and smb_fixture_directory
    smbd, config, port = smb_fixture_server
    with open(os.path.join(smb_fixture_directory, "log", "smbd.out"), "a") as log:
        server = subprocess.Popen(
            [smbd, "-s", config, "--foreground", "--no-process-group"],
            stdin=subprocess.DEVNULL,
            stdout=log,
            stderr=log,
            start_new_session=True,
        )
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as attempt:
            if not attempt.connect_ex(("127.0.0.1", port)):
                return True
        if server.poll() is not None:
            return False
        time.sleep(0.1)
    return False


def put_smb_file(name: str, contents: str | bytes, folder: str = "") -> bool:
    """Writes a file on the SMB fixture's plain share, in `folder` if given, through Samba's own client; see
    smb_command."""
    assert smb_fixture_directory
    local = os.path.join(smb_fixture_directory, "put-" + name)
    with open(local, "wb") as out:
        out.write(contents if isinstance(contents, bytes) else contents.encode())
    return smb_command(f"put {local} {folder + '/' if folder else ''}{name}")


def smb_command(command: str) -> bool:
    """Runs one command of Samba's own client on the SMB fixture's plain share, as another machine would, so that Samba
    breaks the leases on what it changes and tells whoever waits on the share's changes. It hears nothing of a file
    written into its directory on its own machine: it has no kernel notifications on macOS, and leases cover only what
    changes through it."""
    assert smb_fixture_server
    smbclient = hosttools.find("smbclient")
    if not smbclient:
        return False
    _, config, port = smb_fixture_server
    added = subprocess.run(
        [
            smbclient,
            f"--configfile={config}",
            "-p",
            str(port),
            "-U",
            f"{getpass.getuser()}%{SMB_FIXTURE_PASSWORD}",
            "//127.0.0.1/plain",
            "-c",
            command,
        ],
        capture_output=True,
        check=False,
    )
    return added.returncode == 0


def restart_smbd() -> bool:
    """Ends the SMB fixture's smbd and the helpers it started, so every connection to it is lost, as when a server
    restarts, and starts it again on the same port."""
    assert smb_fixture_directory
    subprocess.run(["pkill", "-f", os.path.join(smb_fixture_directory, "smb.conf")], check=False)
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        if subprocess.run(
            ["pgrep", "-f", os.path.join(smb_fixture_directory, "smb.conf")], capture_output=True
        ).returncode:
            break
        time.sleep(0.1)
    return launch_smbd()


def smb_connections() -> int | None:
    """Counts the connections the SMB fixture's smbd holds open, each a client's connection: smbd serves each in a
    process of its own, which lsof finds by the fixture's port and the start of the server's name, since it knows a
    process on macOS by no more than 16 characters."""
    assert smb_fixture_server
    port = smb_fixture_server[2]
    listed = subprocess.run(
        [
            "lsof",
            "-nP",
            "-a",
            "-c",
            os.path.basename(smb_fixture_server[0])[:13],
            f"-iTCP:{port}",
            "-sTCP:ESTABLISHED",
            "-F",
            "n",
        ],
        capture_output=True,
        text=True,
    )
    # lsof exits 1 when it finds nothing, which is no connection.
    if listed.returncode not in (0, 1):
        return None
    return len({line for line in listed.stdout.splitlines() if line.startswith("n") and "->" in line})


def set_memory(command: list[str], size: str) -> None:
    """Replaces the build's configured RAM with `size`, for this run only.

    Replaced in place rather than appended, since QEMU does not reliably honor the second of two -m options. The build
    always writes one; its absence means qemu-command.txt came from something other than this tree's meson.build.
    """
    try:
        at = command.index("-m")
    except ValueError:
        raise SystemExit("The build's QEMU arguments name no -m, so there is nothing to replace.") from None

    command[at + 1] = size


def use_relative_pointer(command: list[str]) -> None:
    """Replaces the machine's tablet with a mouse, which reports motion rather than positions."""
    for index in range(1, len(command)):
        if command[index - 1] == "-device":
            device, separator, properties = command[index].partition(",")
            replacement = {
                "virtio-tablet-pci": "virtio-mouse-pci",
                "virtio-tablet-device": "virtio-mouse-device",
                "usb-tablet": "usb-mouse",
            }.get(device)
            if replacement:
                command[index] = replacement + separator + properties


# The virtio GPU's device ID when a machine has more than one output, which QMP's screendump and a VNC server's
# display= name it by to reach one output.
GPU_ID = "video0"


def set_outputs(command: list[str], count: int) -> None:
    """Gives the virtio GPU `count` outputs, for this run only. QEMU shows only the first until something asks for a
    size for another: tools/drive.py's resize step does, through that output's VNC server. See
    services/displays.md, Testing."""
    if not 1 <= count <= 16:
        raise SystemExit("A virtio GPU has 1 to 16 outputs.")
    for index in range(1, len(command)):
        if command[index - 1] == "-device" and command[index].startswith("virtio-gpu"):
            device = re.sub(r",(id|max_outputs)=[^,]*", "", command[index])
            command[index] = device + f",id={GPU_ID},max_outputs={count}"
            return
    raise SystemExit("The build's machine has no virtio GPU to give outputs to.")


def request_size(path: str, width: int, height: int) -> None:
    """Asks QEMU's VNC server for a screen of this size, which it passes to the guest as a monitor's preferred mode,
    and a size of nothing as the output's display going away. No QMP command reaches that path.

    RFB 3.8 with no security, a shared session, and SetEncodings naming ExtendedDesktopSize, without which QEMU ignores
    SetDesktopSize."""
    connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    connection.settimeout(10.0)
    connection.connect(path)
    try:

        def receive(count: int) -> bytes:
            data = b""
            while len(data) < count:
                more = connection.recv(count - len(data))
                if not more:
                    raise ConnectionError("QEMU's VNC server closed the connection")
                data += more
            return data

        receive(12)
        connection.sendall(b"RFB 003.008\n")
        (count,) = receive(1)
        if 1 not in receive(count):
            raise ConnectionError("QEMU's VNC server wants a password")
        connection.sendall(b"\x01")
        if receive(4) != b"\x00\x00\x00\x00":
            raise ConnectionError("QEMU's VNC server refused the connection")
        connection.sendall(b"\x01")
        # ServerInit: size, pixel format and the name's length, then the name.
        (name_length,) = struct.unpack(">I", receive(24)[20:24])
        receive(name_length)
        connection.sendall(struct.pack(">BBHi", 2, 0, 1, -308))
        connection.sendall(
            struct.pack(">BBHHBB", 251, 0, width, height, 1, 0) + struct.pack(">IHHHHI", 0, 0, 0, width, height, 0)
        )
        # Closing at once can drop the request before QEMU reads it.
        time.sleep(0.5)
    finally:
        connection.close()


def configured_display_size(command: list[str]) -> tuple[int, int]:
    """The virtio GPU's first output's size as the build configured it, or QEMU's own default."""
    for index in range(1, len(command)):
        if command[index - 1] == "-device" and command[index].startswith("virtio-gpu"):
            width = re.search(r"\bxres=(\d+)", command[index])
            height = re.search(r"\byres=(\d+)", command[index])
            return (int(width[1]) if width else 1280, int(height[1]) if height else 800)
    return (1280, 800)


def plug_outputs(paths: list[str], width: int, height: int) -> None:
    """Asks each output's VNC server for a picture `width` by `height` once QEMU has made the server, so a machine with
    --outputs starts with every output's display connected. In a thread of its own, since QEMU makes the servers after
    it starts."""

    def plug() -> None:
        for path in paths:
            deadline = time.monotonic() + 30.0
            while not os.path.exists(path) and time.monotonic() < deadline:
                time.sleep(0.1)
            try:
                request_size(path, width, height)
            except OSError as error:
                print(f"Could not plug in the output behind {path}: {error}", file=sys.stderr)

    threading.Thread(target=plug, daemon=True).start()


def audio_controllers(text: str, architecture: str) -> list[str]:
    """The sound controllers --audio-device names, comma-separated: virtio, usb once, and hda on x86_64."""
    controllers = text.split(",")
    if any(controller not in ("virtio", "hda", "usb") for controller in controllers) or controllers.count("usb") > 1:
        raise SystemExit("--audio-device takes virtio, hda, and usb once.")
    if "hda" in controllers and architecture != "x86_64":
        raise SystemExit("--audio-device hda requires x86_64.")
    return controllers


def attach_audio(
    command: list[str], architecture: str, backend: str, controllers: list[str], microphone: bool = False
) -> None:
    """Attaches one sound device for each controller, all playing into QEMU's audio backend `backend`, which
    mixes them: its name and options, such as "none" or "wav,path=out.wav". With `microphone` each records from the
    backend as well, which has the host open its input. QEMU's USB sound device only plays."""
    device = "virtio-sound-device" if architecture == "aarch64" else "virtio-sound-pci"
    command += ["-audiodev", backend.replace(",", ",id=audio0,", 1) if "," in backend else backend + ",id=audio0"]
    for index, controller in enumerate(controllers):
        if controller == "hda":
            command += [
                "-device",
                f"intel-hda,id=hda{index}",
                "-device",
                f"{'hda-micro' if microphone else 'hda-output'},bus=hda{index}.0,audiodev=audio0",
            ]
        elif controller == "usb":
            command += ["-device", "usb-audio,id=usbaudio,audiodev=audio0,bus=xhci.0,port=3"]
        else:
            # The first stream plays and the second records.
            command += ["-device", device + f",audiodev=audio0,streams={2 if microphone else 1}"]


def runs_on_host(command: list[str]) -> bool:
    """Whether QEMU runs the guest's instructions on the host's processor through an accelerator, such as HVF or KVM,
    rather than translating them with TCG: an accelerator other than tcg first in the machine's `accel=` or in
    `-accel`, or -enable-kvm."""
    if "-enable-kvm" in command:
        return True

    for option, value in zip(command, command[1:]):
        if option == "-accel":
            accelerators = value.split(",")[0]
        elif option in ("-M", "-machine"):
            accelerators = next((part[len("accel=") :] for part in value.split(",") if part.startswith("accel=")), "")
        else:
            continue
        if accelerators and accelerators.split(":")[0] != "tcg":
            return True

    return False


def qemu_command(directory: str, hardware: bool, medium: str = "Boot.disk", firmware: str | None = None) -> list[str]:
    """The machine the build describes, staged in the mode's directory with the media its arguments name relative to
    it, since QEMU runs there. `firmware`, for the virt board, has it boot its disk through UEFI firmware: the build's,
    or the file it names, such as a U-Boot."""
    name = {
        "Desktop.usb": "qemu-command-usb.txt",
        "RamDisk.disk": "qemu-command-ramdisk.txt",
        "RamDisk.img": "qemu-command-ramdisk.txt",
        "Netboot": "qemu-command-network.txt",
        "System.disk": "qemu-command-disk.txt",
    }.get(medium, "qemu-command-hardware.txt" if hardware else "qemu-command.txt")
    if firmware is not None and medium == "Boot.disk":
        name = "qemu-command-firmware.txt"
    path = os.path.join(directory, name)
    if not os.path.exists(path):
        raise SystemExit(
            path + " was not staged: either QEMU or the UEFI firmware was not found when the build was configured, or"
            " this machine has no such device set."
        )

    with open(path, encoding="utf-8") as source:
        command = source.read().splitlines()

    # The build names QEMU by the path it found it at, which a copy of the directory on another machine may not share.
    if not os.path.exists(command[0]):
        found = shutil.which(os.path.basename(command[0]))
        if not found:
            raise SystemExit(
                command[0] + " is not on this machine, and " + os.path.basename(command[0]) + " is not on PATH."
            )
        command[0] = found

    if firmware:
        # The file takes the place of the build's firmware and its variables.
        for _ in range(2):
            at = next(index for index, value in enumerate(command) if value.startswith("if=pflash,"))
            del command[at - 1 : at + 1]
        at = command.index("-m")
        command[at:at] = ["-bios", os.path.abspath(firmware)]
    return command


# The disk tools/run.py --install installs onto, shaped as the laptop's SSD is for an install: an EFI system partition
# holding a file of another system's, which the install must keep, and two empty system slots with room for the system
# volume to grow into. See kernel/disk-boot-proposal.md. A second, empty EFI system partition, SPARE, makes the first
# install name the one it writes with --esp, as a machine with two would. The first EFI system partition holds three
# sets of boot files at once while the second boot's reinstall writes one beside the two installed, each about 17 MB in
# a test build, with room for them to grow.
INSTALL_DISK = "Install.disk"
INSTALL_ESP_SIZE = 128 * 1024 * 1024
INSTALL_SLOT_SIZE = 256 * 1024 * 1024

# Where on it sysinstall puts the boot files: kInstallDirectory (library/setup/bootfiles.h).
INSTALL_DIRECTORIES = {"x86_64": "::/EFI/DesktopOS", "aarch64": "::/EFI/BOOT"}


def make_install_disk(directory: str) -> str:
    """A blank Install.disk, made again for every run so each install starts from nothing."""
    disk = os.path.join(directory, INSTALL_DISK)
    with tempfile.NamedTemporaryFile(suffix=".efi") as other:
        other.write(b"Another system's loader, which an install must leave alone.\n")
        other.flush()
        subprocess.run(
            [
                sys.executable,
                os.path.join(ROOT, "tools", "mkdiskimage.py"),
                "--output",
                disk,
                "--esp-size",
                str(INSTALL_ESP_SIZE),
                "--esp-label",
                "EFI",
                "--esp-serial",
                "45464920",
                "--extra-esp",
                "SPARE",
                "53504152",
                "--entry",
                "/EFI/Other/Other.efi",
                other.name,
                "--empty",
                "Desktop System",
                str(INSTALL_SLOT_SIZE),
                "--slot",
                str(INSTALL_SLOT_SIZE),
            ],
            check=True,
        )
    return disk


def spend_boot_count(disk: str, architecture: str, line: str) -> None:
    """Spends the boot count of the build installed on Install.disk, so its loader starts the build kept beside it
    instead, and gives that build `line` as its command line. See kernel/boot.md#falling-back."""
    check_command_line(line)
    with open(disk + ".map.json", encoding="utf-8") as source:
        esp = next(partition for partition in json.load(source)["partitions"] if partition["kind"] == "esp")
    environment = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    installed = INSTALL_DIRECTORIES[architecture]
    for path, contents in (
        (installed + "/Tries", "0\n"),
        (installed + ".previous/CommandLine.txt", line + "\n"),
    ):
        subprocess.run(
            ["mcopy", "-o", "-i", f"{disk}@@{esp['offset']:d}", "-", path],
            input=contents.encode("utf-8"),
            env=environment,
            check=True,
        )


def install_drive(disk: str) -> list[str]:
    """Install.disk as an NVMe drive, as the laptop's SSD is. Its discards reach the image, as they reach the SSD."""
    drive = f"if=none,format=raw,id=install0,discard=unmap,file={disk}"
    return ["-drive", drive, "-device", "nvme,drive=install0,serial=install0"]


def installed_command(
    directory: str,
    architecture: str,
    disk: str,
    bluetooth: int | None,
    usb: bool,
    cameras: tuple[int, ...] | None,
    headset: tuple[int, ...] | None,
    firmware: str,
) -> list[str]:
    """The later boots of --install: the build's usual machine, with what the installed command line expects and
    Install.disk in place of the boot disk and the system volume. The first are the simulated radio's uplink, the USB
    adapter's network and, when the first boot had them, the port logins arrive at, the other machine on its link, the
    Bluetooth controller at `bluetooth`, over `usb` or not, and the simulated `cameras` and `headset`. No device has a
    bootindex, which would be tried first, so the firmware goes by its own entries, as a PC does, or finds the disk by
    itself. On aarch64 that is the file `firmware`, or the build's. The data volume stays, since the suite writes to
    it."""
    through = firmware if architecture == "aarch64" else None
    command = add_usb_network(add_wireless_uplink(qemu_command(directory, False, firmware=through)))
    if login_fixture:
        command = forward_ports(command, [(login_fixture.port, 22)])
    if neighbor_fixture:
        command += neighbor_fixture.arguments
    if bluetooth:
        command = add_bluetooth(command, bluetooth, usb)
    if cameras:
        command = add_cameras(command, cameras)
    if headset:
        command = add_headset(command, headset[0])
    kept = []
    at = 0
    while at < len(command):
        option = command[at]
        value = command[at + 1] if at + 1 < len(command) else ""
        if option in ("-drive", "-device") and any(
            name in value for name in ("id=boot0", "drive=boot0", "id=desktop0", "drive=desktop0")
        ):
            at += 2
            continue
        kept.append(option)
        at += 1
    at = kept.index("-m")
    return kept[:at] + install_drive(disk) + kept[at:]


# The disk the suite formats with mkdesktopfs, made again for every test run, and the unique GUIDs of its
# partitions, which tools/gpt.py derives from "partition:formattest", "partition:replicatest" and
# "partition:boottest", so no other disk has them. The suite is given the first two GUIDs and formats nothing else.
# The first starts with an ext2 superblock's magic number, as one of another system's might, which mkdesktopfs formats
# only with --force (services/storage.md#formatting-a-partition); the second is blank, and becomes a replica of the
# first (services/storage.md#sending-and-receiving). The third is an EFI system partition holding an empty FAT volume
# labeled BOOTTEST, which only programs given vfs:boot may write (services/files.md#boot-partitions), so every machine
# has one, whatever it boots from. The suite knows its GUID, since naming it in the
# command line would leave too little room for --tests.
FORMAT_DISK = "Format.disk"
FORMAT_DISK_SIZE = 192 * 1024 * 1024
FORMAT_PARTITION_SIZE = 62 * 1024 * 1024
FORMAT_PARTITION = str(gpt.stable_guid("partition", "formattest"))
REPLICA_PARTITION = str(gpt.stable_guid("partition", "replicatest"))
# FAT32 needs 65525 clusters, which mkfatimage makes a sector each.
BOOT_TEST_SIZE = 40 * 1024 * 1024
BOOT_TEST_LABEL = "BOOTTEST"
EXT2_MAGIC_OFFSET = 1080


def make_format_disk(directory: str) -> str:
    """A fresh Format.disk: a GUID partition table and three partitions, one empty but for another file system's
    signature, one blank, and an EFI system partition holding an empty FAT volume."""
    disk = os.path.join(directory, FORMAT_DISK)
    sectors = FORMAT_DISK_SIZE // gpt.SECTOR_SIZE
    first = 1024 * 1024 // gpt.SECTOR_SIZE
    length = FORMAT_PARTITION_SIZE // gpt.SECTOR_SIZE
    boot = first + 2 * length
    boot_length = BOOT_TEST_SIZE // gpt.SECTOR_SIZE
    partitions = [
        gpt.Partition(first, length, gpt.GPT_TYPE_DATA, "Format Test", "formattest"),
        gpt.Partition(first + length, length, gpt.GPT_TYPE_DATA, "Replica Test", "replicatest"),
        gpt.Partition(boot, boot_length, gpt.GPT_TYPE_ESP, "Boot Test", "boottest"),
    ]
    with open(disk, "wb") as handle:
        handle.truncate(FORMAT_DISK_SIZE)
        for lba, data in gpt.guid_partition_table(sectors, partitions, "formattest"):
            handle.seek(lba * gpt.SECTOR_SIZE)
            handle.write(data)
        handle.seek(first * gpt.SECTOR_SIZE + EXT2_MAGIC_OFFSET)
        handle.write(b"\x53\xef")
    # "Boot", which mtools renders as the volume serial 426F-6F74.
    mkfatimage.Volume(disk, boot * gpt.SECTOR_SIZE, BOOT_TEST_LABEL, "426f6f74").format(boot_length)
    return disk


# The disk the suite partitions, made again for every test run beside Format.disk. The suite knows it by this length,
# which no other disk has, and which is enough for what an install needs (services/storage.md#preparing-a-disk); the
# file is sparse. It has no partition table, and starts with an ext2 superblock's magic number, as a disk another
# system's file system has all of does, which is given a table only with --force
# (services/storage.md#partitioning-a-disk).
WHOLE_DISK = "Whole.disk"
WHOLE_DISK_SIZE = 10 * 1024 * 1024 * 1024


def make_whole_disk(directory: str) -> str:
    disk = os.path.join(directory, WHOLE_DISK)
    with open(disk, "wb") as handle:
        handle.truncate(WHOLE_DISK_SIZE)
        handle.seek(EXT2_MAGIC_OFFSET)
        handle.write(b"\x53\xef")
    return disk


# A disk laid out as a Mac's own is, made again for every test run: two of Apple's partitions, one the system may write
# between them, and free space after. Its primary table does not check, which the system would mend from the backup on
# any other disk. The suite knows it by its length, and formats the partition between the others; everything else has
# to be as it was once the machine has stopped (services/storage.md#a-macs-disk).
MAC_DISK = "Mac.disk"
MAC_DISK_SIZE = 97 * 1024 * 1024
MAC_PARTITIONS = [
    gpt.Partition(2048, 16384, gpt.GPT_TYPE_APPLE_BOOT, "Mac Test", "mactest"),
    gpt.Partition(18432, 65536, gpt.GPT_TYPE_DATA, "Beside Mac Test", "besidemactest"),
    gpt.Partition(83968, 65536, gpt.GPT_TYPE_APPLE_APFS, "Container", "macontainer"),
]


def mac_disk() -> bytes:
    disk = bytearray(random.Random(MAC_DISK).randbytes(1024 * 1024) * (MAC_DISK_SIZE // (1024 * 1024)))
    for lba, data in gpt.guid_partition_table(MAC_DISK_SIZE // gpt.SECTOR_SIZE, MAC_PARTITIONS, "mactest"):
        disk[lba * gpt.SECTOR_SIZE : lba * gpt.SECTOR_SIZE + len(data)] = data
    disk[gpt.SECTOR_SIZE + 16] ^= 0xFF
    return bytes(disk)


def make_mac_disk(directory: str) -> str:
    path = os.path.join(directory, MAC_DISK)
    with open(path, "wb") as handle:
        handle.write(mac_disk())
    return path


def check_mac_disk(directory: str) -> bool:
    """Whether a run left all of the disk but the partition between Apple's as it was. edk2 mends the primary table by
    itself when it looks at every disk for one to start, which is not the system's doing."""
    with open(os.path.join(directory, MAC_DISK), "rb") as handle:
        now = handle.read()
    was = bytearray(mac_disk())
    header = slice(gpt.SECTOR_SIZE, 2 * gpt.SECTOR_SIZE)
    table = dict(gpt.guid_partition_table(MAC_DISK_SIZE // gpt.SECTOR_SIZE, MAC_PARTITIONS, "mactest"))
    if now[header] == table[1].ljust(gpt.SECTOR_SIZE, b"\0"):
        was[header] = now[header]
    start = MAC_PARTITIONS[1].first_lba * gpt.SECTOR_SIZE
    end = start + MAC_PARTITIONS[1].sectors * gpt.SECTOR_SIZE
    if (now[:start], now[end:]) == (was[:start], was[end:]):
        return True
    print("\nThe run changed Apple's partitions, or the partition table beside them, on " + MAC_DISK + ".")
    return False


def scratch_drives(command: list[str], disks: list[str]) -> list[str]:
    """Disks of the same kind of device as the data volume, on the next ports of its bus if it is on one. Nothing for a
    machine with no data volume, such as a network boot."""
    for index in range(len(command) - 1):
        if command[index] == "-device" and "drive=data0" in command[index + 1]:
            options = []
            for at, disk in enumerate(disks, 1):
                device = command[index + 1].replace("drive=data0", f"drive=scratch{at}")
                device = re.sub(
                    r"bus=(\w+)\.(\d+)", lambda found, at=at: f"bus={found[1]}.{int(found[2]) + at}", device
                )
                options += ["-drive", f"if=none,format=raw,id=scratch{at},discard=unmap,file={disk}", "-device", device]
            return options
    return []


def claim(directory: str):
    """Hold the mode's directory under out/ for one VM.

    Two QEMUs using the same raw images corrupt the data volume, and the first symptom is an unrelated boot failure. The
    lock is per directory, so both modes and both architectures can run at once.
    """
    lock = open(os.path.join(directory, ".qemu.lock"), "w")  # noqa: SIM115
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as error:
        if error.errno not in (errno.EACCES, errno.EAGAIN):
            raise
        lock.close()
        raise SystemExit(
            "Another QEMU is already running against "
            + os.path.relpath(directory, ROOT)
            + ". Two of them share the volume images and corrupt the data volume."
        ) from error

    return lock


def watch(
    command: list[str],
    directory: str,
    mode: str,
    timeout: float,
    log: str,
    qmp_path: str = "",
    screenshot: str = "",
    environment: dict[str, str] | None = None,
    stop_reason: str = "",
    again: Callable[[], None] | None = None,
    expect_panic: str = "",
    again_console: tuple[str, ...] = (),
    again_cold: bool = False,
    inject: str = "",
    stdin: int | None = None,
) -> int:
    """Run QEMU without a display and report whether the system came up.

    Nothing ends on its own: the machine runs with -no-shutdown, and a booted system keeps running. So this reads the
    debug console until it reports success or failure, then stops the VM itself (QEMU directly, not a wrapper shell,
    since the images stay open until the process holding them exits).

    With `again`, a guest that stops itself as `stop_reason` asks is booted a second time in the same machine: `again`
    prepares that boot, such as by writing its command line, and the reset keeps memory as a warm reset does. That boot
    must then pass and power off. The last boot must also print each line of `again_console`. See boot_again. With
    `again_cold`, the second boot is in a new QEMU instead, whose memory starts empty, as a machine whose memory a reset
    does not keep: only the disks and the firmware's variables carry across.

    With `expect_panic`, the first boot passes by panicking and then being reset, rather than by the suite passing: by
    the kernel itself for "kernel", and by QEMU's watchdog, which QMP reports, for "watchdog". `inject`, if any, is what
    QEMU's monitor is told when the suite says it is ready for the panic. `stdin` is a file the machine's serial port
    reads, in place of this program's own input.
    """
    success = SUCCESS[mode]
    process = subprocess.Popen(
        command,
        cwd=directory,
        stdin=stdin,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=environment,
        start_new_session=True,
    )
    deadline = time.monotonic() + timeout
    transcript = ""
    outcome = 1
    qmp = None
    next_marker = 0
    next_usb_network = 0
    failed_at = None

    # Set when the guest says it is about to stop, which it prints before the success line, so this is always decided
    # before success can match. `stopping_at` is when that wait began; its presence means everything else has passed.
    expect_stop = False
    stopping_at = None

    # Suspends: how many the harness has woken, and when QEMU reported the one it has not woken yet asleep. The same for
    # suspends to idle, which the console reports.
    wakes_sent = 0
    suspended_at = None
    freezes_woken = 0
    frozen_at = None

    # Where in the transcript this boot began, since a second boot is judged by its own lines.
    boot_start = 0

    # How long the guest has to stop itself once that is expected.
    stop_seconds = GUEST_STOP_SECONDS

    # When QMP first reported a reset while a panic was expected and none had been read: the kernel's own restart
    # follows its report at once, so the report may still be on its way through the console.
    reset_seen_at = None

    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)

    try:
        while True:
            remaining = deadline - time.monotonic()
            if failed_at is not None:
                remaining = failed_at + FAILURE_DRAIN_SECONDS - time.monotonic()
                if remaining <= 0:
                    break
            elif stopping_at is not None:
                # Still reading the console, since lines explaining a slow shutdown are printed during it.
                if guest_stopped(qmp, stop_reason):
                    sys.stdout.flush()
                    if expect_panic:
                        watchdog = any(held.get("event") == "WATCHDOG" for held in qmp.events)
                        if expect_panic == "watchdog" and not watchdog:
                            print("\nThe machine reset, but not through its watchdog.", file=sys.stderr)
                            break
                        if expect_panic == "kernel" and watchdog:
                            print("\nThe watchdog reset the machine before the kernel restarted it.", file=sys.stderr)
                            break
                        if expect_panic == "watchdog":
                            print("\nThe system panicked and its watchdog reset it.", file=sys.stderr)
                        else:
                            print("\nThe system panicked and restarted itself.", file=sys.stderr)
                        expect_panic = ""
                        stop_seconds = GUEST_STOP_SECONDS
                    else:
                        print("\nThe system came up and stopped itself.", file=sys.stderr)
                    if again is not None and again_cold:
                        print(
                            "Booting it again in a new machine, whose memory starts empty.\n",
                            file=sys.stderr,
                            flush=True,
                        )
                        again()
                        qmp.close()
                        qmp = None
                        selector.unregister(process.stdout)
                        stop(process)
                        process = subprocess.Popen(
                            command,
                            cwd=directory,
                            stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT,
                            env=environment,
                            start_new_session=True,
                        )
                        selector.register(process.stdout, selectors.EVENT_READ)
                        again = None
                        stop_reason = GUEST_STOP_REASONS["off"]
                        boot_start = len(transcript)
                        expect_stop = False
                        stopping_at = None
                        deadline = time.monotonic() + timeout
                        continue
                    if again is not None:
                        print("Booting it again in the same machine.\n", file=sys.stderr, flush=True)
                        again()
                        boot_again(qmp)
                        again = None
                        stop_reason = GUEST_STOP_REASONS["off"]
                        boot_start = len(transcript)
                        expect_stop = False
                        stopping_at = None
                        deadline = time.monotonic() + timeout
                        continue
                    # What the machine said last may still be on its way when QMP says that it stopped.
                    drained = time.monotonic() + FAILURE_DRAIN_SECONDS
                    while missing := [line for line in again_console if line not in transcript[boot_start:]]:
                        left = drained - time.monotonic()
                        if left <= 0 or not selector.select(left):
                            break
                        data = os.read(process.stdout.fileno(), 65536)
                        if not data:
                            break
                        text = data.decode("utf-8", "replace")
                        sys.stdout.write(text)
                        sys.stdout.flush()
                        transcript += text
                    if missing:
                        print(f'The console did not say "{missing[0]}".', file=sys.stderr)
                        break
                    outcome = 0
                    break

                remaining = stopping_at + stop_seconds - time.monotonic()
                if remaining <= 0:
                    seen = sorted({held.get("event", "?") for held in qmp.events})
                    sys.stdout.flush()
                    print(
                        '\nThe guest did not stop itself with "'
                        + stop_reason
                        + '" within '
                        + str(int(stop_seconds))
                        + " seconds. QEMU reported: "
                        + (", ".join(seen) if seen else "nothing")
                        + ".",
                        file=sys.stderr,
                    )
                    break
            elif remaining <= 0:
                print("\nNothing said the system came up within " + str(int(timeout)) + " seconds.", file=sys.stderr)
                break

            # A machine its watchdog reset before the kernel said what was stuck has nothing more to say. A reset the
            # kernel is expected to make itself is given the time it takes the rest of the report to be read.
            if expect_panic and qmp is not None and stopping_at is None:
                collect_events(qmp)
                events = {held.get("event") for held in qmp.events}
                if events & {"SHUTDOWN", "RESET"} and expect_panic == "kernel" and "WATCHDOG" not in events:
                    if reset_seen_at is None:
                        reset_seen_at = time.monotonic()
                    reset_early = time.monotonic() >= reset_seen_at + FAILURE_DRAIN_SECONDS
                else:
                    reset_early = bool(events & {"WATCHDOG", "SHUTDOWN", "RESET"})
                if reset_early:
                    sys.stdout.flush()
                    print("\nThe machine reset before the kernel panicked.", file=sys.stderr)
                    break

            # An asleep guest prints nothing, so this is checked whether or not the console has more.
            if qmp is not None and stopping_at is None:
                if suspended_at is None and guest_suspends(qmp) > wakes_sent:
                    suspended_at = time.monotonic()
                if suspended_at is not None and time.monotonic() >= suspended_at + SUSPEND_WAKE_SECONDS:
                    qmp.execute("system_wakeup")
                    wakes_sent += 1
                    suspended_at = None
                if frozen_at is None and transcript.count(FREEZE_MARKER, boot_start) > freezes_woken:
                    frozen_at = time.monotonic()
                if frozen_at is not None and time.monotonic() >= frozen_at + SUSPEND_WAKE_SECONDS:
                    qmp.execute("system_powerdown")
                    freezes_woken += 1
                    frozen_at = None

            if not selector.select(min(remaining, 0.25 if qmp is not None else 1.0)):
                if process.poll() is not None:
                    if failed_at is None and stopping_at is None:
                        print("\nQEMU exited before the system came up.", file=sys.stderr)
                    if stopping_at is not None:
                        continue
                    break
                continue

            data = os.read(process.stdout.fileno(), 65536)
            if not data:
                if failed_at is None and stopping_at is None:
                    print("\nThe debug console ended before the system came up.", file=sys.stderr)
                if stopping_at is not None:
                    # From here, a closed console is what a stopped machine looks like. The event still decides, so wait
                    # out the remaining time for it.
                    selector.unregister(process.stdout)
                    while not guest_stopped(qmp, stop_reason) and (time.monotonic() < stopping_at + GUEST_STOP_SECONDS):
                        time.sleep(0.05)

                    if guest_stopped(qmp, stop_reason):
                        print("\nThe system came up and stopped itself.", file=sys.stderr)
                        outcome = 0
                    else:
                        print(
                            "\nThe console ended without the guest stopping itself.",
                            file=sys.stderr,
                        )

                break

            text = data.decode("utf-8", "replace")
            sys.stdout.write(text)
            sys.stdout.flush()
            transcript += text

            while qmp_path and next_marker < len(MARKERS) and MARKERS[next_marker] in transcript:
                marker = MARKERS[next_marker]
                if qmp is None:
                    qmp = Qmp(qmp_path, deadline)
                provoke(qmp, marker)
                next_marker += 1

            while (
                qmp_path
                and next_usb_network < len(USB_NETWORK_MARKERS)
                and USB_NETWORK_MARKERS[next_usb_network] in transcript
            ):
                if qmp is None:
                    qmp = Qmp(qmp_path, deadline)
                provoke(qmp, USB_NETWORK_MARKERS[next_usb_network])
                next_usb_network += 1

            for request in [request for request in console_requests if request in transcript]:
                console_requests.pop(request)()

            current = transcript[boot_start:]
            expect_stop = expect_stop or (STOP_MARKER in current)

            if expect_panic and qmp is None and LOCKUP_MARKER in current:
                qmp = Qmp(qmp_path, deadline)
                if inject:
                    said = qmp.execute("human-monitor-command", {"command-line": inject})
                    if said:
                        sys.stdout.flush()
                        print(f'\nQEMU\'s monitor answered "{inject}" with: {str(said).strip()}', file=sys.stderr)

            if qmp_path and qmp is None and (SUSPEND_MARKER in transcript or FREEZE_MARKER in transcript):
                qmp = Qmp(qmp_path, deadline)

            if failed_at is not None:
                continue

            failures = {found.group(0) for found in FAILURE.finditer(current)}
            if expect_panic and failures == {"KERNEL PANIC:"}:
                # The panic this run asked for. What remains is the reset, which only QMP can report.
                if stopping_at is None:
                    if qmp is None:
                        qmp = Qmp(qmp_path, deadline)
                    stopping_at = time.monotonic()
                    stop_seconds = LOCKUP_RESET_SECONDS if expect_panic == "watchdog" else LOCKUP_RESTART_SECONDS
                continue

            if failures:
                failed_at = time.monotonic()
                continue

            if success.search(current):
                sys.stdout.flush()

                # A run that requested a stop is not over until the machine stops. The suite has passed; what remains is
                # the final step, which nothing in the guest can report since the guest is gone.
                if stop_reason and expect_stop:
                    if qmp is None:
                        qmp = Qmp(qmp_path, deadline)
                    stopping_at = time.monotonic()
                    continue

                print("\nThe system came up.", file=sys.stderr)
                outcome = 0
                break

        if failed_at is not None:
            sys.stdout.flush()
            print("\nThe boot failed. The lines above say where.", file=sys.stderr)
    finally:
        selector.close()
        if screenshot and qmp_path:
            try:
                if qmp is None:
                    qmp = Qmp(qmp_path, time.monotonic() + 10.0)

                qmp.screendump(os.path.abspath(screenshot))
                print("The screen is in " + screenshot + ".", file=sys.stderr)
            except (OSError, TimeoutError, ConnectionError, RuntimeError) as failure:
                print("The screen could not be captured: " + str(failure), file=sys.stderr)

        if qmp is not None:
            qmp.close()
        stop(process)
        with open(log, "w", encoding="utf-8") as into:
            into.write(transcript)
        print("The console is in " + log + ".", file=sys.stderr)

    return outcome


def stop(process: subprocess.Popen) -> None:
    # QEMU's render server and its workers inherit this private process group.
    # Retire them even when QEMU itself has already exited.
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        pass
    except PermissionError:
        if process.poll() is None:
            process.terminate()
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except PermissionError:
            process.kill()
        process.wait()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("mode", nargs="?", default="test", choices=MODES, help="what to build (default: test)")
    parser.add_argument("architecture", nargs="?", default="x86_64", choices=ARCHITECTURES, help="what to build it for")
    parser.add_argument(
        "--headless",
        action="store_true",
        help="no window: capture the debug console, and exit non-zero unless the system comes up",
    )
    parser.add_argument(
        "--audio",
        choices=("coreaudio", "none", "pa", "pipewire", "wav"),
        help="attach sound with this QEMU backend (default: no sound device)",
    )
    parser.add_argument(
        "--audio-device",
        default="virtio",
        help="sound controllers, comma-separated: virtio, hda (x86_64 only) or usb, one device each",
    )
    parser.add_argument(
        "--bluetooth",
        choices=("console", "usb"),
        default="console",
        help="how the simulated Bluetooth controller is reached: a virtio console, or a USB adapter",
    )
    parser.add_argument(
        "--microphone",
        action="store_true",
        help="record from the host's microphone through --audio's backend (--audio none always records silence)",
    )
    parser.add_argument("--audio-file", default="audio.wav", help="host WAV output path for --audio wav")
    parser.add_argument(
        "--debug",
        action="store_true",
        help="halt at reset with a gdb stub on :1234, booting with aslr=0 unless --command-line names aslr",
    )
    parser.add_argument(
        "--forward",
        type=forwarded_port,
        action="append",
        default=[],
        metavar="PORT[:GUEST]",
        help="connect TCP PORT on this machine's loopback to PORT, or to GUEST, on the guest's virtio network, as a"
        " debugger on this machine reaches lldb-server listening there, or ssh the guest's port 22. Repeatable. See"
        " ports/lldb/README.md and services/ssh.md",
    )
    parser.add_argument(
        "--relative-pointer",
        action="store_true",
        help="replace the emulated tablet with a relative mouse, for games that capture the pointer",
    )
    parser.add_argument(
        "--outputs",
        type=int,
        default=1,
        metavar="N",
        help="give the virtio GPU N outputs, each with a display plugged in at the first's size, or with --mac"
        " --hardware and N of 2 a monitor in the HDMI port; a headless test run only. See services/displays.md",
    )
    parser.add_argument(
        "--wide-panel",
        action="store_true",
        help="with --mac --hardware, a built-in display known to be Display P3, which is many times slower to draw to",
    )
    parser.add_argument(
        "--graphics",
        choices=("auto", "cpu", "vulkan"),
        default="auto",
        help="cpu or auto: the guest draws with the CPU. vulkan: a Venus GPU, which on macOS is the UTM machine's",
    )
    parser.add_argument(
        "--utm",
        default="/Applications/UTM.app",
        metavar="APP",
        help="UTM bundle supplying the Mac Vulkan host runtime",
    )
    parser.add_argument(
        "--hardware",
        action="store_true",
        help="the emulated real devices rather than the virtio ones: the four images on SATA"
        " behind an AHCI controller, and, in place of the virtio input pair, the PS/2 keyboard and"
        " mouse of the PC's own 8042 or a USB keyboard and tablet on the virt board, which has no"
        " 8042; x86_64 also uses a UEFI framebuffer display. The same build either way, since"
        " what differs is the machine QEMU is given and"
        " not what was compiled for it",
    )
    parser.add_argument(
        "--mac",
        action="store_true",
        help="give the ARM kernel what an M1 Pro Mac has in place of the virt board's interrupt controller, timers'"
        " interrupts, serial port, watchdog and memory, and ten processors started as a Mac's are. See"
        " tools/macmodel/README.md",
    )
    parser.add_argument(
        "--iommu",
        nargs="?",
        const="default",
        choices=("amd", "intel", "dart"),
        help="give the machine an IOMMU, which the kernel drives: on the virt board an SMMUv3 in front of PCIe,"
        " with the virtio devices but entropy moved to PCI behind it; on the PC an AMD-Vi unit (amd, the default)"
        " or a VT-d one (intel) in front of every PCI device; with --mac, dart is the Mac's own, with its PCIe host in"
        " place of the board's and the devices there. A test run also gets QEMU's iommu-testdev. See kernel/iommu.md",
    )
    parser.add_argument(
        "--usb",
        action="store_true",
        help="a USB drive to plug in by hand, and the QEMU monitor on a socket to plug it with",
    )
    parser.add_argument(
        "--tpm",
        nargs="?",
        const="fifo",
        choices=TPM_INTERFACES,
        help="give the machine a TPM 2.0, emulated by swtpm, on the FIFO interface (default) or, on the PC, crb. A"
        " test run's starts empty each time, and its suite then requires the driver; a production run's keeps its state"
        " in out/<arch>/production/tpm, which --fresh empties with the data volume. See drivers/tpm.md",
    )
    parser.add_argument(
        "--power",
        default="off",
        choices=("off", "restart", "none"),
        help="how a headless test run ends: off stops the machine through the power service and"
        " restart restarts it, both asserted through the QMP event the guest raises. none leaves"
        " the suite starting the shell the way it always did, which is what a person wants when"
        " they mean to look at the machine afterwards. Ignored outside a headless test run.",
    )
    parser.add_argument(
        "--lockup",
        choices=("soft", "hard", "stack", "check"),
        help="boot the PC test build to hang one of its processors, at dispatch level (soft) or with every interrupt"
        " masked (hard), to overflow a kernel stack (stack), or to take a machine check exception (check): the kernel"
        " must panic and restart the machine, or for hard halt and leave the restart to the hardware watchdog, and the"
        " machine boots again to find the panic in the last boot's log. See kernel/watchdog.md.",
    )
    parser.add_argument(
        "--command-line",
        default="",
        metavar="WORDS",
        help="what the boot loader hands the kernel, which every process can read and which the"
        " Loader gives meaning to. See library/commandline.md.",
    )
    parser.add_argument(
        "--memory",
        metavar="SIZE",
        help="RAM for this run in QEMU's own notation (16G, 2048M), in place of the build's"
        " qemu_memory. Above four gigabytes the machine has a second memory region and a real"
        " MMIO hole, which is what a physical PC has and the default does not",
    )
    parser.add_argument(
        "--usb-image",
        action="store_true",
        help="boot Desktop.usb as a single USB stick, which is what a physical machine is given:"
        " firmware starts the EFI system partition on it and the system then reaches the same"
        " device for its volumes. Implies the emulated real devices, so --hardware adds nothing",
    )
    parser.add_argument(
        "--disk",
        action="store_true",
        help="boot the two virtio disks a virtual machine is given and the release packages: System.disk, holding the"
        " boot partition and the system volume, which each build replaces, and User.disk, holding the data volume,"
        " which is kept between runs, like Data.img, until the build makes a new one or --fresh asks. User.disk is"
        " first made --disk-size, whose rest the data volume takes at its first boot"
        " (services/storage.md#a-first-boot)",
    )
    parser.add_argument(
        "--disk-size",
        type=parse_size,
        default=DEFAULT_DISK_SIZE,
        metavar="SIZE",
        help="how large --disk makes a new user disk, in QEMU's notation (default: %(default)s); a larger one is kept",
    )
    parser.add_argument(
        "--ram-disk",
        action="store_true",
        help="boot with the system and data volumes as RAM disks and no other drive attached: on the PC from"
        " RamDisk.disk, whose EFI system partition carries them, and on the ARM boards from RamDisk.img, the ramdisk"
        " with them behind the boot archive. The volumes are reached through drivers/ramdisk, as they are after a"
        " network boot. Writes to the data volume last only until the machine stops",
    )
    parser.add_argument(
        "--network",
        action="store_true",
        help="boot over the network with no drive attached: the firmware fetches the EFI loader from"
        " QEMU's own DHCP and TFTP server, and the loader fetches the kernel, the boot archive and"
        " the same RAM disks as --ram-disk from there. What tools/netboot.py does for a physical PC",
    )
    parser.add_argument(
        "--firmware",
        nargs="?",
        const="",
        metavar="FILE",
        help="boot the aarch64 board's disk through UEFI firmware and the EFI loader, as a real machine does, where it"
        " is otherwise given the kernel directly: through FILE, such as U-Boot's u-boot.bin for the board, or by"
        " default the edk2 QEMU or the system has. With --install, FILE starts the installed disk",
    )
    parser.add_argument(
        "--install",
        action="store_true",
        help="boot three times: over the network with a blank NVMe disk attached, where the suite installs this build"
        " onto the disk with sysinstall, then from that disk alone, then from it again with the installed build's"
        " boot count spent. The first two boots' consoles are kept in install.log and installed.log."
        " Test builds only",
    )
    parser.add_argument(
        "--screenshot",
        metavar="PATH",
        help="write what the guest is displaying when the run ends. The kernel console draws"
        " pixels, so this is how to read it; needs --headless, which is where QMP is",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        help="how long a headless run waits (seconds), boot included; each boot of --install waits this long. By"
        f" default {int(TIMEOUT_SECONDS)}, or {int(EMULATED_TIMEOUT_SECONDS)} where QEMU emulates the processor rather"
        " than running the guest on the host's, as for x86_64 on Apple silicon",
    )
    parser.add_argument("--build-only", action="store_true", help="build, and do not start QEMU")
    parser.add_argument(
        "--no-build",
        action="store_true",
        help="boot what out/<arch>/<mode> already holds, without configuring or building and without build/,"
        " as on a machine the out directory was copied to. Its volumes are as earlier runs left them, so"
        " a test run there may find UsbTest.img changed",
    )
    parser.add_argument(
        "--fresh",
        action="store_true",
        help="start from the data volume the build made, discarding what earlier runs wrote to it",
    )
    parser.add_argument(
        "--trace",
        nargs="?",
        const="all",
        metavar="CATEGORIES",
        help="trace this run: boot with these categories (default: all) on the command line, then"
        " write trace.json and print a report of where the time went. See library/trace.md.",
    )
    parser.add_argument(
        "--tests",
        metavar="NAMES",
        help="run only these of the test suite's tests, comma-separated, by the names runTest gives"
        " them; case, spaces and punctuation are ignored. A name that matches no test that ran"
        " fails the run. See apps/testsuite/README.md.",
    )
    arguments = parser.parse_args()

    if arguments.tests is not None and arguments.mode != "test":
        raise SystemExit("--tests chooses tests of the test build, and the production build runs none.")

    if arguments.lockup and (
        arguments.architecture != "x86_64"
        or arguments.mode != "test"
        or not arguments.headless
        or arguments.install
        or arguments.tests is not None
    ):
        raise SystemExit(
            "--lockup is a headless PC test run of its own: only the PC has a hardware watchdog and keeps its log"
            " across the reset, and it chooses its own tests."
        )

    if arguments.mac:
        if arguments.architecture != "aarch64":
            raise SystemExit("--mac is a machine for the aarch64 build.")
        if arguments.tpm or arguments.disk or arguments.graphics == "vulkan":
            raise SystemExit("--tpm, --disk and --graphics vulkan need the virt board, which --mac replaces.")

    if arguments.iommu in ("amd", "intel") and arguments.architecture != "x86_64":
        raise SystemExit("--iommu amd and --iommu intel are the PC's units; the virt board has one kind.")

    if arguments.iommu == "dart" and not arguments.mac:
        raise SystemExit("--iommu dart is a Mac's unit, and needs --mac.")

    if arguments.iommu and arguments.graphics == "vulkan":
        raise SystemExit("--iommu needs the ordinary virtio GPU, which --graphics vulkan replaces.")

    if arguments.tpm and arguments.graphics == "vulkan" and sys.platform == "darwin":
        raise SystemExit("--tpm needs QEMU's own machine, which --graphics vulkan replaces with UTM's.")

    if arguments.outputs != 1 and (
        arguments.mode != "test"
        or not arguments.headless
        or (arguments.graphics == "vulkan" and sys.platform == "darwin")
        or (arguments.hardware and not (arguments.mac and arguments.outputs == 2))
    ):
        raise SystemExit(
            "--outputs is a headless test run's: it plugs the other outputs in through VNC servers QEMU makes for them,"
            " which needs a virtio GPU and not UTM's machine. --mac --hardware has two outputs at most."
        )

    if arguments.wide_panel and not (arguments.mac and arguments.hardware):
        raise SystemExit("--wide-panel needs --mac --hardware.")

    if arguments.usb and arguments.headless:
        raise SystemExit(
            "--usb is for plugging a device in by hand, and --headless stops the machine as soon as it"
            " comes up. The headless test build plugs its own in, over QMP."
        )

    if arguments.install and (
        arguments.mode != "test"
        or not arguments.headless
        or arguments.hardware
        or arguments.usb_image
        or arguments.ram_disk
        or arguments.disk
    ):
        raise SystemExit("--install is a headless test run of its own, and takes no other boot medium.")

    media = [
        medium
        for medium, chosen in (
            ("Desktop.usb", arguments.usb_image),
            ("RamDisk.disk" if arguments.architecture == "x86_64" else "RamDisk.img", arguments.ram_disk),
            ("Netboot", arguments.network or arguments.install),
            ("System.disk", arguments.disk),
        )
        if chosen
    ]
    if "Desktop.usb" in media and arguments.architecture != "x86_64":
        raise SystemExit("--usb-image is a PC boot medium; the virt board takes its kernel directly.")
    if len(media) > 1:
        raise SystemExit("--usb-image, --ram-disk, --network and --disk are different boot media; choose one.")
    if arguments.disk and arguments.hardware:
        raise SystemExit("--disk is the virtio device set's two disks, so --hardware has nothing to change.")
    if (arguments.ram_disk or arguments.network) and arguments.hardware:
        raise SystemExit("--ram-disk and --network attach no drives, so there is no storage for --hardware to change.")

    medium = media[0] if media else "Boot.disk"
    if arguments.firmware is not None:
        if arguments.architecture != "aarch64":
            raise SystemExit("--firmware is for the aarch64 virt board; the PC always boots through its own.")
        if (media and not arguments.install) or arguments.hardware or arguments.mac or arguments.graphics == "vulkan":
            raise SystemExit(
                "--firmware boots the virtio device set's boot disk, and takes no other machine or medium."
            )

    if arguments.no_build:
        if arguments.build_only or arguments.fresh:
            raise SystemExit("--build-only and --fresh need the build, which --no-build leaves alone.")
        directory = output_directory(arguments.architecture, arguments.mode)
        for name in [medium] + ([USER_DISK] if medium == "System.disk" else []):
            if not os.path.exists(os.path.join(directory, name)):
                raise SystemExit(os.path.join(directory, name) + " is not there for --no-build to boot.")
    else:
        # --install's later boots start through the entry the first adds, which an earlier run's would stand in for.
        directory = prepare(arguments.mode, arguments.architecture, medium, arguments.fresh, arguments.install)
    if medium == "System.disk":
        # Sparse, so the room costs nothing until the guest writes to it.
        disk = os.path.join(directory, USER_DISK)
        if os.path.getsize(disk) < arguments.disk_size:
            os.truncate(disk, arguments.disk_size)
    if arguments.build_only:
        return 0

    # The first boot of --install is over the network, which the build's own firmware does.
    firmware = None if arguments.install else arguments.firmware
    command = qemu_command(directory, arguments.hardware, medium, firmware)
    if arguments.timeout is None:
        arguments.timeout = TIMEOUT_SECONDS if runs_on_host(command) else EMULATED_TIMEOUT_SECONDS
    controllers = audio_controllers(arguments.audio_device, arguments.architecture)
    if controllers != ["virtio"] and not arguments.audio:
        raise SystemExit("--audio-device requires --audio.")
    if arguments.microphone and arguments.audio in (None, "wav"):
        raise SystemExit("--microphone requires --audio coreaudio, pa, pipewire or none.")
    microphone = arguments.microphone or arguments.audio == "none"
    if arguments.audio:
        backend = arguments.audio
        if arguments.audio == "wav":
            backend += ",path=" + os.path.abspath(arguments.audio_file).replace(",", ",,")
        attach_audio(command, arguments.architecture, backend, controllers, microphone)
    if arguments.relative_pointer:
        use_relative_pointer(command)
    if arguments.install:
        global install_fixture
        install_fixture = os.path.join(directory, "Netboot")
        install_disk = make_install_disk(directory)
        command = command[: command.index("-m")] + install_drive(install_disk) + command[command.index("-m") :]

    line = arguments.command_line
    bluetooth = None
    cameras = None
    headset = None

    # After --command-line's words, so they do not conflict: the Loader takes the last occurrence, and --trace is the
    # more specific request.
    if arguments.trace:
        line = (line + " trace=" + arguments.trace).strip()
    line = (line + " graphics=" + arguments.graphics).strip()

    # One word however the names are spelled: the suite ignores what is not a letter or digit, so a space becomes a
    # hyphen rather than ending the option.
    if arguments.tests:
        line = (line + " tests=" + re.sub(r"\s+", "-", arguments.tests.strip())).strip()

    # The suite has a display plugged in and taken out over the network, and the system drives no card QEMU emulates.
    if arguments.outputs != 1 and arguments.hardware:
        at = command.index("user,model=e1000e")
        command[at - 1 : at + 1] = ["-netdev", "user,id=net0", "-device", "virtio-net-device,netdev=net0"]

    # How the suite ends, read only by the suite. Passed on every run so a value left from an earlier run cannot decide
    # this one, the same rule the whole command line follows.
    if arguments.mode == "test":
        if arguments.audio:
            recording = microphone and any(controller != "usb" for controller in controllers)
            line = (line + " audiotest=" + ("recording" if recording else "required")).strip()
            if len(controllers) > 1:
                line = (line + f" audiodevices={len(controllers)}").strip()
        elif arguments.mac and arguments.hardware:
            line = (line + " audiotest=recording").strip()
        # Devices with no hardware, whose drivers are in the test media: a GPU for Linux in a virtual machine
        # (drivers/testgpu), with the network a radio, and for its one test, since the line has little room, a bus
        # (drivers/testbus).
        software = [] if arguments.lockup else ["testgpu"]
        if software and (not arguments.tests or "endEnumeratingBus" in arguments.tests):
            software.append("testbus")
        # The virtio device sets attach a network and the hardware sets none, so the suite is told which rather than
        # passing when a driver failed to bind. With a network, it also gets an echo server, a DNS server, two time
        # servers, an HTTP and an HTTPS server and an SSH server on this machine to reach. A lockup run runs no test
        # that uses them, and needs the room on the command line.
        if not arguments.lockup and any(argument.startswith("virtio-net-") for argument in command):
            line = (
                line
                + f" nettest=required netecho={start_echo_server()} netdns={start_dns_server()}"
                + f" netntp={start_ntp_server()} netntprefuse={start_ntp_server(refuse=True)}"
                + f" nethttp={start_http_server(tls=False)} nethttps={start_http_server(tls=True)}"
                + f" {start_ssh_server()} {start_smb_server()}"
            ).strip()
            if has_ipv6_resolver():
                line += " netdns6=required"
            command = add_neighbor(add_logins(command))
            line = (line + " netneighbor=1") if neighbor_fixture else line
            command = add_wireless_uplink(command)
            software.append("wirelesssim")
            line = (line + f" wirelesstest={WIRELESS_UPLINK_ADDRESS}").strip()
            # The USB adapter is plugged in over QMP, which only a headless run has.
            if arguments.headless:
                command = add_usb_network(command)
                line = (line + f" usbnettest={USB_NETWORK_ADDRESS}").strip()
            # With Bluetooth, the suite steers the simulated peripherals at the ports btports lists; without, it skips
            # those checks.
            if bluetooth := start_bluetooth(directory):
                if arguments.bluetooth == "usb":
                    adapter = start_usb(directory, command[0], "bluetooth", "--controller", str(bluetooth[0]))
                    if not adapter:
                        sys.exit("--bluetooth usb needs a QEMU with usb-redir.")
                    bluetooth = (*adapter, *bluetooth[1:])
                command = add_bluetooth(command, bluetooth[0], arguments.bluetooth == "usb")
                line = (line + " btports=" + ",".join(str(port) for port in bluetooth[1:])).strip()
            # With the simulated cameras, the suite steers them at the port camport names.
            if cameras := start_usb(directory, command[0], "cameras"):
                command = add_cameras(command, cameras)
                line = (line + f" camport={cameras[-1]}").strip()
            # And the simulated headset, which it plugs in, at headsetport.
            if headset := start_usb(directory, command[0], "headset"):
                command = add_headset(command, headset[0])
                line = (line + f" headsetport={headset[-1]}").strip()
        if software:
            line = (line + " software=" + ",".join(software)).strip()
        line = (line + " power=" + (arguments.power if arguments.headless else "none")).strip()
        if drives := scratch_drives(
            command, [make_format_disk(directory), make_whole_disk(directory), make_mac_disk(directory)]
        ):
            command = command[: command.index("-m")] + drives + command[command.index("-m") :]
            line = (line + f" formattest={FORMAT_PARTITION} replicatest={REPLICA_PARTITION}").strip()
        # The user disk is a disk image after its first boot, which useFirstBoot checks.
        if medium == "System.disk":
            line = (line + " firstboottest=1").strip()
    if arguments.install:
        line = (line + " installtest=write").strip()
    if arguments.lockup:
        line = (
            f"{line} tests=lockup lockuptest={arguments.lockup} watchdog={LOCKUP_WATCHDOG_SECONDS} debughang=1"
        ).strip()
        if lockup_reset(arguments.lockup) == "watchdog":
            line += " panicrestart=0"

    if arguments.memory:
        set_memory(command, arguments.memory)
    if arguments.outputs != 1 and not arguments.hardware:
        set_outputs(command, arguments.outputs)
    if arguments.headless:
        command += ["-display", "none"]
    elif sys.platform != "darwin":
        command += window_arguments()
    if arguments.debug:
        command += ["-s", "-S"]
        # The kernel at its link address, so a debugger reads it against Kernel.dbg as it is, unless the
        # command line already says otherwise (kernel/layout.md#debugging).
        if not re.search(r"(^|\s)aslr=", line):
            line = (line + " aslr=0").strip()
    if arguments.forward:
        command = forward_ports(command, arguments.forward)
    if arguments.usb:
        monitor_port = MONITOR_PORTS[arguments.mode, arguments.architecture]
        command += usb_arguments(directory, monitor_port)
        announce(monitor_port)
    if arguments.tpm:
        command = add_tpm(
            command, arguments.architecture, start_tpm(directory, arguments.mode != "test"), arguments.tpm
        )
        if arguments.mode == "test":
            line = (line + " tpmtest=required").strip()

    # Last, so the devices added above for this run are moved behind the IOMMU with the rest. A test run also gets
    # QEMU's iommu-testdev, which drivers/iommutest makes write where translation should let it and where it should
    # not. The Mac model has one of its own behind its own IOMMU.
    if arguments.iommu == "dart":
        line = (line + " iommutest=required").strip()
    elif arguments.iommu:
        command = add_iommu(command, arguments.architecture, arguments.iommu)
        if arguments.mode == "test":
            memory = command.index("-m")
            command = [*command[:memory], "-device", "iommu-testdev", *command[memory:]]
            line = (line + " iommutest=required").strip()

    # A PC that restarts itself boots again in the same machine, whose memory survives as a warm reset leaves it, and
    # that boot checks the first one's last line came across in the kept log. The virt board keeps no log across a
    # reset, and its command line cannot change between boots. See kernel/boot.md#the-kept-log.
    #
    # A --lockup run's second boot does the same with the panic the first boot restarted after, and for a soft
    # lockup the warning before it, which the stuck processor always gives; a silent one's can come after its panic.
    # The hard lockup and the stack overflow boot again in a new QEMU, whose memory starts empty as the laptop's comes
    # back unreadable, so the panic's text reaches it only through the firmware variables the panic wrote; the soft
    # lockup and the machine check keep memory, so their second boots find both and keep memory's
    # (kernel/watchdog.md#the-panics-text).
    #
    # The second boot also reports the panic record the first left in the clock's alarm (kernel/watchdog.md#the-panic-
    # record): the lockup's panic, or that a restarted boot ended without one. A new QEMU's clock starts without it, so
    # the cold boots check only the text.
    again = None
    expected = None
    again_console: tuple[str, ...] = ()
    again_cold = arguments.lockup in ("hard", "stack")
    from_variables = "Panic text: the last boot's log came from the firmware variables its panic wrote"
    if arguments.lockup == "soft":
        expected = "Lockup-watchdog:,soft-lockup)"
        again_console = (
            "Panic record: the last boot panicked, a soft lockup",
            "Panic text: the last boot's panic wrote",
        )
    elif arguments.lockup == "check":
        # "Machine check exception on processor 1 (", the one the error was given to rather than whichever reported, and
        # its bank, each cut to fit in what the machine keeps of the command line.
        expected = "on-processor-1-(,bank-4:"
        again_console = (
            "Panic record: the last boot panicked, a machine check",
            "Panic text: the last boot's panic wrote",
        )
    elif arguments.lockup == "stack":
        expected = "Kernel-stack-overflow:"
        again_console = (from_variables,)
    elif arguments.lockup:
        expected = "hard-lockup)"
        again_console = (from_variables,)
    elif (
        arguments.mode == "test"
        and arguments.headless
        and arguments.power == "restart"
        and arguments.architecture == "x86_64"
        and not arguments.install
    ):
        expected = "Restarting-the-machine."
        again_console = ("Panic record: the last boot ended without a panic.",)
    elif arguments.mac and arguments.mode == "test" and arguments.power == "off":
        again_console = (macmodel.TURNED_OFF,)
    if expected:
        # The fixtures the first boot's suites reach are left out: the second boot's read none of them, and with them
        # the line passes what the machine keeps.
        kept = re.sub(
            r"\b(?:tests|power|lockuptest|watchdog|debughang|panicrestart|net\w*|bt\w*|usbnettest|wirelesstest|audio\w*)=\S*",
            "",
            line,
        ).split()
        # After a restart, a guest the first boot left running resumes as it was saved.
        tests = "previous-log,linux-restarted" if expected == "Restarting-the-machine." else "previous-log"
        again_line = " ".join([*kept, "tests=" + tests, "power=off", "previouslog=" + expected])
        again = functools.partial(set_command_line, directory, command, again_line, medium)

    lock = claim(directory)
    try:
        # QEMU delivers what the guest sends to its host address on this machine's loopback.
        if medium == "Netboot":
            netboot.listen_for_loader("127.0.0.1")
        set_command_line(directory, command, line, medium)
        if arguments.mac:
            own_pcie = arguments.iommu == "dart"
            command = macmodel.convert(
                command, directory, arguments.hardware, own_pcie, arguments.outputs != 1, arguments.wide_panel
            )
        runtime = select_runtime(build_directory(arguments.architecture), arguments)
        temporary = tempfile.TemporaryDirectory(prefix="desktop-gpu-") if runtime else nullcontext(None)
        with temporary as private:
            environment = None
            if runtime:
                command = runtime.command(command, os.path.join(private, "spice.sock"))
                environment = runtime.environment()
            if isinstance(runtime, utm_runtime.Runtime) and not arguments.headless:
                result = interactive_utm(command, directory, runtime, private, environment, arguments.relative_pointer)
            else:
                result = run_qemu(command, directory, arguments, environment, again, again_console, again_cold)
                if result == 0 and "formattest=" in line and not check_mac_disk(directory):
                    result = 1

            # The second boot takes its command line from what the first installed.
            if arguments.install and result == 0:
                os.replace(os.path.join(directory, "run.log"), os.path.join(directory, "install.log"))
                print("\nThe install finished. Booting from the disk it wrote.\n", flush=True)
                second = installed_command(
                    directory,
                    arguments.architecture,
                    install_disk,
                    bluetooth and bluetooth[0],
                    arguments.bluetooth == "usb",
                    cameras,
                    headset,
                    arguments.firmware or "",
                )
                if arguments.memory:
                    set_memory(second, arguments.memory)
                result = run_qemu([*second, "-display", "none"], directory, arguments, environment)

            # The third boots the same disk with the installed build's boot count spent, so its loader starts the build
            # kept before it.
            if arguments.install and result == 0:
                os.replace(os.path.join(directory, "run.log"), os.path.join(directory, "installed.log"))
                print("\nThe installed build passed. Booting it with its tries spent.\n", flush=True)
                fallback_line = re.sub(r"\b(?:tests|installtest)=\S*", "", line).split()
                spend_boot_count(
                    install_disk,
                    arguments.architecture,
                    " ".join([*fallback_line, "installtest=fallback", "tests=boot-fallback"]),
                )
                third = installed_command(
                    directory,
                    arguments.architecture,
                    install_disk,
                    bluetooth and bluetooth[0],
                    arguments.bluetooth == "usb",
                    cameras,
                    headset,
                    arguments.firmware or "",
                )
                if arguments.memory:
                    set_memory(third, arguments.memory)
                result = run_qemu([*third, "-display", "none"], directory, arguments, environment)
    finally:
        lock.close()

    if arguments.trace:
        report(directory)

    return result


def add_iommu(command: list[str], architecture: str, kind: str) -> list[str]:
    """The machine with its IOMMU, and its virtio devices told to require translation (iommu_platform), without
    which QEMU's virtio devices reach memory at physical addresses whatever the IOMMU says. Such a device is
    modern-only.

    The PC's unit is a device, placed right after the machine so that it exists before any PCI device QEMU creates and
    covers them all. AMD-Vi's model translates for QEMU's own devices only with dma-remap, and under KVM either remaps
    interrupts only where QEMU emulates the I/O APIC, which is kernel-irqchip=split.

    The virt board builds an SMMUv3 into itself when asked, in front of its PCIe root complex only, so its virtio
    devices move from virtio-mmio to virtio-pci, where the SMMU translates them. The entropy device stays on
    virtio-mmio, untranslated, keeping that transport and a device no IOMMU translates covered."""
    machine = command.index("-M") + 1
    if architecture != "aarch64":
        unit = ["-device", "intel-iommu,intremap=on" if kind == "intel" else "amd-iommu,intremap=on,dma-remap=on"]
        split = ",kernel-irqchip=split" if "accel=kvm" in command[machine] else ""
        moved = [*command[:machine], command[machine] + split, *unit, *command[machine + 1 :]]
        for index in range(1, len(moved)):
            device = moved[index].partition(",")[0]
            if moved[index - 1] == "-device" and device.startswith("virtio-") and device.endswith("-pci"):
                moved[index] += ",iommu_platform=on,disable-legacy=on"
        return moved

    moved = [*command[:machine], command[machine] + ",iommu=smmuv3", *command[machine + 1 :]]
    for index in range(1, len(moved)):
        device, separator, properties = moved[index].partition(",")
        if (
            moved[index - 1] == "-device"
            and device.startswith("virtio-")
            and device.endswith("-device")
            and device != "virtio-rng-device"
        ):
            moved[index] = (
                device.removesuffix("-device")
                + "-pci"
                + separator
                + properties
                + ",iommu_platform=on,disable-legacy=on"
            )
    return moved


# The second virtio network device the simulated radio's access points bridge to, on a QEMU user network of its own
# so a station joined over the simulated air gets its own lease, its own IPv6 prefix and its own routes. See
# drivers/wireless.md.
WIRELESS_UPLINK_ADDRESS = "52:54:00:12:34:57"
WIRELESS_UPLINK_NETWORK = "10.0.3.0/24"
WIRELESS_UPLINK_IPV6_NETWORK = "fec1::/64"

# QEMU's usb-net for useUsbEthernet: a user-mode network of its own, which the suite's ARP check knows as
# 10.0.4.0/24, plugged in over QMP only for that test.
USB_NETWORK_ADDRESS = "52:54:00:12:34:59"
USB_NETWORK = "10.0.4.0/24"
USB_NETWORK_IPV6 = "fec2::/64"


def add_usb_network(command: list[str]) -> list[str]:
    """The user-mode network QEMU's usb-net joins once the suite asks for the adapter, which provoke plugs in."""
    return [*command, "-netdev", f"user,id=usbnet0,net={USB_NETWORK},ipv6-net={USB_NETWORK_IPV6}"]


def forwarded_port(text: str) -> tuple[int, int]:
    """What --forward names: a port of this machine's, and the guest's it reaches, the same one unless it says."""
    here, _, there = text.partition(":")
    return int(here), int(there or here)


def forward_ports(command: list[str], ports: list[tuple[int, int]]) -> list[str]:
    """Has each port of this machine's loopback reach the port of the guest's beside it, through the user network the
    first virtio network device is on."""
    for index in range(1, len(command)):
        if command[index - 1] == "-netdev" and command[index].startswith("user,id=net0"):
            forwards = "".join(f",hostfwd=tcp:127.0.0.1:{here}-:{there}" for here, there in ports)
            return [*command[:index], command[index] + forwards, *command[index + 1 :]]
    raise SystemExit("--forward needs the virtio network, which --hardware and --network do not attach")


def use_private_network(command: list[str], socket: str) -> list[str]:
    """Puts the first virtio network device on the network another QEMU serves at `socket`, a Unix stream socket, in
    place of the user network, which would reach this machine and everything it reaches."""
    private = f"stream,id=net0,server=off,addr.type=unix,addr.path={socket},reconnect-ms=1000"
    networks = [index for index in range(1, len(command)) if command[index - 1] == "-netdev"]
    if len(networks) != 1 or not command[networks[0]].startswith("user,id=net0"):
        raise SystemExit("--private-network needs a machine whose one network is the virtio one")
    return [*command[: networks[0]], private, *command[networks[0] + 1 :]]


# The host side of the suite's Bluetooth tests (drivers/bluetooth.md#testing-under-qemu): RootCanal, the virtual
# controller the guest reaches through a virtio console port of this name, and a simulated mouse on Bumble, from a
# virtual environment run.py keeps in step with tools/bluetooth/requirements.txt.
BLUETOOTH_REQUIREMENTS = os.path.join(ROOT, "tools", "bluetooth", "requirements.txt")
BLUETOOTH_ENVIRONMENT = os.path.join(ROOT, "build", "bluetooth-venv")
BLUETOOTH_PORT_NAME = "bluetooth-h4"


def bluetooth_python() -> str | None:
    """The Python of build/bluetooth-venv, made or remade when tools/bluetooth/requirements.txt changed. Nothing when
    it cannot be made, such as with no network to reach PyPI."""
    python = os.path.join(BLUETOOTH_ENVIRONMENT, "bin", "python")
    stamp = os.path.join(BLUETOOTH_ENVIRONMENT, "requirements.txt")
    with open(BLUETOOTH_REQUIREMENTS, encoding="utf-8") as requirements:
        wanted = requirements.read()

    # Two runs, one per architecture, can start at once; one makes it while the other waits.
    os.makedirs(os.path.dirname(BLUETOOTH_ENVIRONMENT), exist_ok=True)
    lock = os.open(BLUETOOTH_ENVIRONMENT + ".lock", os.O_RDONLY | os.O_CREAT, 0o644)
    try:
        fcntl.flock(lock, fcntl.LOCK_EX)
        try:
            with open(stamp, encoding="utf-8") as installed:
                current = installed.read()
        except FileNotFoundError:
            current = None
        if current == wanted and os.path.exists(python):
            return python

        print("Installing RootCanal and Bumble into build/bluetooth-venv.", file=sys.stderr, flush=True)
        shutil.rmtree(BLUETOOTH_ENVIRONMENT, ignore_errors=True)
        made = subprocess.run([sys.executable, "-m", "venv", BLUETOOTH_ENVIRONMENT], check=False).returncode == 0
        if made:
            install = [python, "-m", "pip", "install", "--quiet", "--disable-pip-version-check", "-r"]
            made = subprocess.run([*install, BLUETOOTH_REQUIREMENTS], check=False).returncode == 0
        if not made:
            print(
                "Could not install RootCanal and Bumble; the suite's Bluetooth checks will be skipped.", file=sys.stderr
            )
            return None
        shutil.copyfile(BLUETOOTH_REQUIREMENTS, stamp)
        return python
    finally:
        os.close(lock)


def free_port() -> int:
    """A loopback TCP port nothing listens on now, for a helper to listen on."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


# The simulated peripherals, each a script in tools/bluetooth: the mouse, keyboard, gamepad and headphones the suite
# pairs with, and the phone it hears. Their order is that of the suite's list (apps/testsuite/peripheral.h).
PERIPHERALS = ("mouse", "keyboard", "phone", "gamepad", "headphones")


def relay_promptly(port: int) -> int:
    """Relays each connection to the port returned to `port` on this machine, acknowledging what comes from there at
    once. RootCanal writes a packet's kind and then the packet, which TCP holds back until the kind is acknowledged.
    That takes 40 ms when left to Linux, too long for a voice. macOS has no option for it."""
    server = socket.create_server(("127.0.0.1", 0))

    def pump(source: socket.socket, sink: socket.socket) -> None:
        with contextlib.suppress(OSError):
            while data := source.recv(65536):
                if hasattr(socket, "TCP_QUICKACK"):
                    source.setsockopt(socket.IPPROTO_TCP, socket.TCP_QUICKACK, 1)
                sink.sendall(data)
        for end in (source, sink):
            with contextlib.suppress(OSError):
                end.shutdown(socket.SHUT_RDWR)

    def accept() -> None:
        while True:
            near, _ = server.accept()
            try:
                far = socket.create_connection(("127.0.0.1", port))
            except OSError:
                near.close()
                continue
            for end in (near, far):
                end.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            for ends in ((near, far), (far, near)):
                threading.Thread(target=pump, args=ends, daemon=True).start()

    threading.Thread(target=accept, daemon=True).start()
    return server.getsockname()[1]


def start_bluetooth(output: str) -> tuple[int, ...] | None:
    """Starts RootCanal and PERIPHERALS, logging to rootcanal.log and <peripheral>.log beside run.log. Returns
    RootCanal's HCI port, relayed, for QEMU's console port to connect to, then each peripheral's control port in order,
    for the suite to steer them through; nothing where they cannot be installed. All end with this program."""
    python = bluetooth_python()
    if not python:
        return None

    test, hci, link, link_ble = (free_port() for _ in range(4))
    with open(os.path.join(output, "rootcanal.log"), "w") as log:
        ports = [f"-test_port={test}", f"-hci_port={hci}", f"-link_port={link}", f"-link_ble_port={link_ble}"]
        rootcanal = subprocess.Popen(
            [python, "-m", "rootcanal", *ports],
            cwd=output,
            stdout=log,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
    atexit.register(stop, rootcanal)

    # Ready once its test port listens, which it opens with the others. Probing the HCI port instead would make a
    # controller for each probe. It greets whoever connects to the test port, with a length and then as much text, and
    # aborts if the greeting cannot be written, so the probe stays until it has the whole of it.
    deadline = time.monotonic() + 30
    while True:
        try:
            with (
                socket.create_connection(("127.0.0.1", test), timeout=1) as probe,
                probe.makefile("rb") as greeting,
            ):
                greeting.read(int.from_bytes(greeting.read(4), "little"))
            break
        except OSError:
            if rootcanal.poll() is not None or time.monotonic() > deadline:
                sys.exit("RootCanal did not start; see rootcanal.log.")
            time.sleep(0.2)
    hci = relay_promptly(hci)

    ports = []
    for peripheral in PERIPHERALS:
        with open(os.path.join(output, f"{peripheral}.log"), "w") as log:
            script = os.path.join(ROOT, "tools", "bluetooth", f"{peripheral}.py")
            started = subprocess.Popen(
                [python, "-I", script, "--controller", f"tcp-client:127.0.0.1:{hci}"],
                stdout=subprocess.PIPE,
                stderr=log,
                text=True,
                start_new_session=True,
            )
        atexit.register(stop, started)
        ready = started.stdout.readline().split()
        if len(ready) != 2 or ready[0] != "ready":
            sys.exit(f"The simulated {peripheral} did not start; see {peripheral}.log.")
        ports.append(int(ready[1]))
    return (hci, *ports)


def add_bluetooth(command: list[str], hci_port: int, usb: bool) -> list[str]:
    """Adds a Bluetooth controller. With `usb` it is the adapter tools/usb/bluetooth.py listens for at `hci_port`, in
    the first xHCI controller. Otherwise it is RootCanal's HCI port, through a virtio console beside the first virtio
    network device, on the same transport, with one port named for Bluetooth."""
    chardev = f"socket,id=bluetooth,host=127.0.0.1,port={hci_port},nodelay=on"
    if usb:
        return [*command, "-chardev", chardev, "-device", "usb-redir,id=bluetooth,chardev=bluetooth,bus=xhci.0,port=6"]
    for index in range(1, len(command)):
        if command[index - 1] == "-device" and command[index].startswith("virtio-net-"):
            transport = command[index].split(",")[0].removeprefix("virtio-net-")
            console = [
                "-chardev",
                chardev,
                "-device",
                f"virtio-serial-{transport},id=bluetoothserial,max_ports=2",
                "-device",
                f"virtserialport,bus=bluetoothserial.0,chardev=bluetooth,name={BLUETOOTH_PORT_NAME}",
            ]
            return command[: index + 1] + console + command[index + 1 :]
    return command


def start_usb(output: str, qemu: str, name: str, *options: str) -> tuple[int, ...] | None:
    """Starts tools/usb/<name>.py, which plays USB devices, logging to usb-<name>.log beside run.log. Returns the ports
    it says it listens on; nothing where `qemu` has no usb-redir. It ends with this one."""
    if subprocess.run([qemu, "-device", "usb-redir,help"], capture_output=True, check=False).returncode != 0:
        return None
    with open(os.path.join(output, f"usb-{name}.log"), "w") as log:
        # Not isolated from its own directory, where the module they share is.
        started = subprocess.Popen(
            [sys.executable, "-E", "-s", os.path.join(ROOT, "tools", "usb", f"{name}.py"), *options],
            stdout=subprocess.PIPE,
            stderr=log,
            text=True,
            start_new_session=True,
        )
    atexit.register(stop, started)
    ready = started.stdout.readline().split()
    if not ready or ready[0] != "ready":
        sys.exit(f"tools/usb/{name}.py did not start; see usb-{name}.log.")
    return tuple(int(port) for port in ready[1:])


def add_cameras(command: list[str], cameras: tuple[int, ...]) -> list[str]:
    """Plugs the cameras cameras.py listens for at the first two ports into the first xHCI controller's last two root
    ports. Its third is where the suite steers them."""
    added = []
    for name, port, root in zip(("color", "infrared"), cameras, (7, 8)):
        added += [
            "-chardev",
            f"socket,id=camera-{name},host=127.0.0.1,port={port}",
            "-device",
            f"usb-redir,id=camera-{name},chardev=camera-{name},bus=xhci.0,port={root}",
        ]
    return [*command, *added]


def add_headset(command: list[str], port: int) -> list[str]:
    """Has the first xHCI controller's third root port take the headset headset.py listens for at `port`, or the
    fourth beside a sound device on the third (attach_audio)."""
    return [
        *command,
        "-chardev",
        f"socket,id=headset,host=127.0.0.1,port={port},nodelay=on",
        "-device",
        f"usb-redir,id=headset,chardev=headset,bus=xhci.0,port={4 if '-audiodev' in command else 3}",
    ]


def add_wireless_uplink(command: list[str]) -> list[str]:
    """Adds the uplink beside the first virtio network device, on the same transport."""
    for index in range(1, len(command)):
        if command[index - 1] == "-device" and command[index].startswith("virtio-net-"):
            model = command[index].split(",")[0]
            uplink = [
                "-netdev",
                f"user,id=uplink0,net={WIRELESS_UPLINK_NETWORK},ipv6-net={WIRELESS_UPLINK_IPV6_NETWORK}",
                "-device",
                f"{model},netdev=uplink0,mac={WIRELESS_UPLINK_ADDRESS}",
            ]
            return command[: index + 1] + uplink + command[index + 1 :]
    return command


def report(directory: str) -> None:
    """Decodes the trace from this run's captured console.

    Two outputs for different readers: the report is ranked text for investigating a slowdown and diffing against
    another run, and trace.json is for ui.perfetto.dev when a timeline is needed.
    """
    log = os.path.join(directory, "run.log")
    if not os.path.exists(log):
        return

    tool = os.path.join(ROOT, "tools", "trace-report.py")
    subprocess.run(
        [sys.executable, tool, log, "--mode", "json", "--output", os.path.join(directory, "trace.json")],
        check=False,
    )
    print()
    subprocess.run([sys.executable, tool, log], check=False)
    print("The trace is in " + os.path.join(directory, "trace.json") + ".")


def window_arguments() -> list[str]:
    """The options that show the machine's display on Linux: a window, or where there is no window system, as over ssh,
    a VNC server on the loopback."""
    if linux_runtime.has_window_system():
        return ["-display", "sdl"]
    port = free_port_from(VNC_PORT)
    print(
        f"No window system here, so the display is a VNC server on 127.0.0.1:{port}. From another machine:\n"
        f"  ssh -L {port}:127.0.0.1:{port} {socket.gethostname()}\nand open vnc://127.0.0.1:{port}",
        flush=True,
    )
    return ["-display", "none", "-vnc", f"127.0.0.1:{port - VNC_PORT}"]


def free_port_from(first: int) -> int:
    """The first TCP port from `first` on that nothing on the loopback listens on."""
    for port in range(first, first + 100):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe, suppress(OSError):
            probe.bind(("127.0.0.1", port))
            return port
    raise SystemExit(f"No port from {first} to {first + 99} is free for the display's VNC server.")


def graphics_runtime(
    directory: str, architecture: str, utm: Path = utm_runtime.DEFAULT_APP
) -> linux_runtime.Runtime | utm_runtime.Runtime:
    """What --graphics vulkan boots on this machine. See tools/linux_runtime.py and tools/utm/README.md."""
    if sys.platform == "darwin":
        return utm_runtime.Runtime(directory, architecture, utm)
    return linux_runtime.Runtime(architecture)


def select_runtime(directory: str, arguments) -> linux_runtime.Runtime | utm_runtime.Runtime | None:
    # auto keeps the ordinary QEMU path, which needs nothing installed beyond QEMU. With vulkan the test suite requires
    # a working Vulkan device.
    if arguments.graphics != "vulkan":
        return None

    runtime = graphics_runtime(directory, arguments.architecture, Path(arguments.utm))
    try:
        runtime.build(viewer=not arguments.headless)
        print(runtime.probe(), flush=True)
        return runtime
    except (utm_runtime.Unavailable, OSError, subprocess.SubprocessError) as error:
        raise SystemExit(f"Vulkan host unavailable: {error}") from error


def interactive_utm(
    command: list[str],
    directory: str,
    runtime: utm_runtime.Runtime,
    private: str,
    environment: dict[str, str],
    relative_pointer: bool = False,
) -> int:
    process = subprocess.Popen(command, cwd=directory, env=environment, start_new_session=True)
    viewer = None
    try:
        deadline = time.monotonic() + 20
        socket_path = os.path.join(private, "spice.sock")
        while not os.path.exists(socket_path):
            if process.poll() is not None:
                return process.returncode or 1
            if time.monotonic() >= deadline:
                raise RuntimeError("QEMU did not create its SPICE socket")
            time.sleep(0.05)
        viewer_command = [str(runtime.viewer / "Contents/MacOS/DesktopViewer"), socket_path]
        if relative_pointer:
            viewer_command.append("--relative-pointer")
        viewer = subprocess.Popen(viewer_command, env=environment, start_new_session=True)
        while viewer.poll() is None and process.poll() is None:
            time.sleep(0.05)
        return process.returncode if process.returncode is not None else viewer.returncode
    finally:
        if viewer:
            stop(viewer)
        stop(process)


def lockup_reset(lockup: str | None) -> str:
    """What resets the machine after a --lockup run's panic: the hardware watchdog for a hard lockup, whose run boots
    with panicrestart=0 so that the panic halts and the watchdog is tested, and the kernel itself for the others. See
    kernel/watchdog.md#testing."""
    if not lockup:
        return ""
    return "watchdog" if lockup == "hard" else "kernel"


def run_qemu(
    command: list[str], directory: str, arguments, environment=None, again=None, again_console=(), again_cold=False
) -> int:
    stop_reason = GUEST_STOP_REASONS["restart" if arguments.lockup else arguments.power]
    if not arguments.headless:
        return subprocess.run(command, cwd=directory, check=False, env=environment).returncode

    log = os.path.join(directory, "run.log")

    # The test build hot-plugs its USB device over QMP, and screenshots are taken through it, so either needs a socket
    # only this run can reach. The stick starts on the first xHCI controller and provoke puts the hub on the second, so
    # the hotplug test reaches a device through each. A Mac with its own PCIe host has neither.
    if arguments.mode == "test" or arguments.screenshot:
        with tempfile.TemporaryDirectory(prefix="desktop-qmp-") as private:
            qmp_path = os.path.join(private, "qmp.sock")
            if arguments.mode == "test" and any(word.startswith("qemu-xhci") for word in command):
                command += [
                    "-blockdev",
                    "driver=file,node-name=usbfile,filename=" + os.path.join(directory, "UsbTest.img"),
                    "-blockdev",
                    "driver=raw,node-name=usbtest,file=usbfile",
                    "-device",
                    "usb-storage,id=usb-root,bus=xhci.0,port=1,drive=usbtest",
                ]

            command += ["-qmp", "unix:" + qmp_path + ",server=on,wait=off"]
            stdin = None
            if arguments.mac and arguments.hardware:
                stdin, serial = os.pipe()
                console_requests[BREAK_SPEAKERS_MARKER] = lambda: os.write(serial, macmodel.BREAK_SPEAKERS)
                if arguments.outputs != 1:
                    display_fixture[1] = lambda present: os.write(serial, macmodel.monitor_change(present))
            elif arguments.outputs != 1:
                heads = [os.path.join(private, f"vnc-{head}.sock") for head in range(1, arguments.outputs)]
                for head, path in enumerate(heads, start=1):
                    command += ["-vnc", f"unix:{path},id=head{head},display={GPU_ID},head={head}"]
                size = configured_display_size(command)
                for head, path in enumerate(heads, start=1):
                    display_fixture[head] = lambda present, path=path: request_size(
                        path, *(size if present else (0, 0))
                    )
                plug_outputs(heads, *size)
            return watch(
                command,
                directory,
                arguments.mode,
                arguments.timeout,
                log,
                qmp_path,
                arguments.screenshot or "",
                environment,
                stop_reason,
                again,
                lockup_reset(arguments.lockup),
                again_console,
                again_cold,
                MACHINE_CHECK if arguments.lockup == "check" else "",
                stdin,
            )

    return watch(
        command,
        directory,
        arguments.mode,
        arguments.timeout,
        log,
        environment=environment,
    )


if __name__ == "__main__":
    sys.exit(main())
