#!/usr/bin/env python3
"""Build and boot DesktopOS under QEMU.
Test builds use build-<arch>; production uses build-<arch>-production.
Read QEMU arguments from the build's qemu-command.txt.
--headless captures the debug console and exits according to test results; a production
build boots at log=info so that the line saying it came up is kept.
--command-line sets boot arguments for this run; see library/commandline.md.
--hardware uses SATA disks, PS/2 or USB input, and a UEFI framebuffer display on x86_64.
--usb adds an unattached drive and monitor support for manual hotplug.
--memory gives this run a different amount of RAM than the build configured.
--usb-image boots everything off one USB stick, the way a physical machine does.
--graphics chooses the CPU QEMU path or the UTM-backed Vulkan path on macOS."""

from __future__ import annotations

import argparse
import errno
import fcntl
import json
import os
import re
import selectors
import signal
import socket
import subprocess
import sys
import tempfile
import time
from contextlib import nullcontext

from utm_runtime import Runtime, Unavailable

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

MODES = ("test", "production")
ARCHITECTURES = ("x86_64", "aarch64")

# Wait for the complete test suite or the desktop shell's first presented frame.
SUCCESS = {
    "test": re.compile(r"All system tests passed\."),
    "production": re.compile(r"Desktop shell is ready\."),
}

# And what says it did not, in either build: a suite that failed, a program the loader could not
# start, a panic, or a CPU that cannot run the target instruction set.
FAILURE = re.compile(
    r"failed with \d+ failed check|could not be started|KERNEL PANIC:|has encountered a problem|CPU requires x86-64-v3"
)

# How long to keep reading after a failure matches. A panic prints its reason first and its
# processor snapshots and stack trace afterwards.
FAILURE_DRAIN_SECONDS = 3.0

# Where --usb puts the monitor. One port per build directory, because the lock lets the two modes
# and the two architectures run at once, and each of them would otherwise want the same one.
MONITOR_PORTS = {
    ("test", "x86_64"): 4444,
    ("production", "x86_64"): 4445,
    ("test", "aarch64"): 4446,
    ("production", "aarch64"): 4447,
}

# Where the boot disk's FAT partition starts, which is what mtools has to be told before it can
# reach a file inside it. tools/mkfatimage.py's default, which meson.build does not override.
BOOT_PARTITION_OFFSET = 1024 * 1024

# Where the EFI loader looks for the kernel command line on the boot volume. See
# kernel/machine/pc/efi/loader.cpp.
COMMAND_LINE_PATH = "::/Desktop/System/CommandLine.txt"


# Lines the running system prints to ask for something only the emulator can do, in the order it
# prints them. Each is matched once, and `provoke` below says what to do about it.
MARKERS = (
    "USB-HOTPLUG remove-root",
    "USB-HOTPLUG add-nested",
    "USB-HOTPLUG remove-nested",
    "USB-HOTPLUG reinsert-nested",
    "USB-HOTPLUG complete",
    "ACPI-EVENT power-button",
)

# And the line that says the guest is about to stop itself. Not one of the markers above: those are
# matched in order, because each is provoked once and the one before it has to have happened first.
# This one needs no provoking and its predecessors do not all occur on every machine -- the ACPI
# button is x86-64 alone -- so it is looked for on its own.
STOP_MARKER = "POWER-STOP requested"

# What the guest says as it stops, per --power, as the `reason` QEMU puts on the event.
#
# QEMU is started with -no-reboot -no-shutdown, so a guest that stops does not take QEMU with it: it
# raises an event and the VM is paused. Watching for that is a stronger assertion than QEMU exiting
# would be, because the reason says the guest did it and says which of the two it did -- and with
# -no-reboot a guest reset arrives as SHUTDOWN rather than RESET, so the event name alone would not.
GUEST_STOP_REASONS = {"off": "guest-shutdown", "restart": "guest-reset", "none": ""}

# How long to wait for that event after the suite says everything passed. The sequence ends every
# program and flushes every volume first, so it is not instant.
GUEST_STOP_SECONDS = 30.0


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

    def execute(self, command: str, arguments: dict | None = None) -> None:
        self.serial += 1
        message = {"execute": command, "id": self.serial}
        if arguments:
            message["arguments"] = arguments
        self.stream.write(json.dumps(message).encode("utf-8") + b"\n")
        while True:
            response = self.receive()
            if "event" in response:
                # Kept rather than dropped. Unplugging is asynchronous, and the event saying it
                # finished can arrive while any later command is waiting for its own reply.
                self.events.append(response)
                continue
            if response.get("id") != self.serial:
                continue
            if "error" in response:
                raise RuntimeError("QMP " + command + " failed: " + response["error"]["desc"])
            return

    def screendump(self, path: str) -> None:
        """A PPM of what the guest is displaying, which is the only way to read a console made of
        pixels. QEMU writes the file itself, so this waits for the command rather than the file."""
        self.execute("screendump", {"filename": path})

    def unplug(self, identifier: str) -> None:
        """Removes a device and waits for QEMU to finish letting go of it.

        device_del only asks. The device is unrealized later, and its drive stays claimed until it
        is -- so plugging the same drive into a new device without waiting fails with a permission
        conflict, which is what made this test flaky.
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


def guest_stopped(qmp: Qmp, reason: str) -> bool:
    """Whether the guest has said it stopped itself, without waiting for it to.

    `data.guest` is what separates a guest that reached \\_S5 or PSCI SYSTEM_OFF from a stop
    anything else asked for, and `data.reason` says which of the two it did. Events already
    collected are searched too: QMP events arrive while any command is waiting for its reply, so
    the one being looked for may have been read already.

    Does not block, because the caller is also reading the guest's console and a wait here would
    stop it -- which would lose exactly the lines that say why a stop did not happen.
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

    return any(
        held.get("event") in ("SHUTDOWN", "RESET")
        and held.get("data", {}).get("guest")
        and held.get("data", {}).get("reason") == reason
        for held in qmp.events
    )


def provoke(qmp: Qmp, marker: str) -> None:
    if marker == MARKERS[5]:
        # The ACPI power button, which is the one event a q35 guest can be made to take without
        # attaching hardware to it. QEMU raises the fixed event and goes on running; what the guest
        # does about it is the guest's business, and this one only reports it.
        qmp.execute("system_powerdown")
    elif marker == MARKERS[0]:
        qmp.unplug("usb-root")
    elif marker == MARKERS[1]:
        qmp.execute(
            "device_add",
            {"driver": "usb-hub", "id": "usb-hub", "bus": "xhci.0", "port": "2"},
        )
        qmp.execute(
            "device_add",
            {
                "driver": "usb-storage",
                "id": "usb-hot",
                "drive": "usbtest",
                "bus": "xhci.0",
                "port": "2.1",
            },
        )
    elif marker == MARKERS[2]:
        qmp.unplug("usb-hot")
    elif marker == MARKERS[3]:
        qmp.execute(
            "device_add",
            {
                "driver": "usb-storage",
                "id": "usb-hot",
                "drive": "usbtest",
                "bus": "xhci.0",
                "port": "2.1",
            },
        )


def usb_arguments(directory: str, port: int) -> list[str]:
    """The drive a person plugs in, and the monitor they plug it with.

    The image is a pair of block nodes and not a -drive, which would be shorter: a -drive is
    released along with the device that was using it, so the second time the same stick is plugged
    in there is no longer a drive of that name to plug. A node stays whether anything holds it.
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
    """Say where the monitor is and what to type at it, since neither is discoverable."""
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


def build_directory(mode: str, architecture: str) -> str:
    suffix = "" if mode == "test" else "-" + mode
    return os.path.join(ROOT, "build-" + architecture + suffix)


def configure(directory: str, mode: str, architecture: str) -> None:
    command = [
        "meson",
        "setup",
        directory,
        "--cross-file",
        os.path.join(ROOT, "cross", architecture + "-elf.ini"),
        "-Dbuild_mode=" + mode,
    ]

    # llvm-libc's header generator needs PyYAML and the RPC step needs pycapnp, neither of which is
    # in a system Python. The virtualenv in the tree is where they are, and a directory configured
    # without it fails partway through the first build rather than at configure time.
    interpreter = os.path.join(ROOT, ".venv", "bin", "python3")
    if os.path.exists(interpreter):
        command += ["-Dhdrgen_python=" + interpreter, "-Drpc_python=" + interpreter]

    subprocess.run(command, cwd=ROOT, check=True)


def configured_mode(directory: str) -> str:
    options = os.path.join(directory, "meson-info", "intro-buildoptions.json")
    if not os.path.exists(options):
        return ""

    with open(options, encoding="utf-8") as source:
        for option in json.load(source):
            if option["name"] == "build_mode":
                return option["value"]

    return ""


def verify(directory: str, mode: str) -> None:
    """Refuse to run somebody else's build out of a directory that is named for this one.

    A directory configured before this option existed answers nothing until a build has regenerated
    its introspection, which is why an empty answer is not a wrong one.
    """
    existing = configured_mode(directory)
    if existing and existing != mode:
        raise SystemExit(
            os.path.basename(directory)
            + " is configured for "
            + existing
            + ", not "
            + mode
            + ". Delete it, or configure it with -Dbuild_mode="
            + mode
            + "."
        )


def configured_trace(directory: str) -> str:
    options = os.path.join(directory, "meson-info", "intro-buildoptions.json")
    with open(options, encoding="utf-8") as source:
        for option in json.load(source):
            if option["name"] == "trace_categories":
                return str(option["value"])

    return ""


def prepare(directory: str, mode: str, architecture: str, extra: str | None = None) -> None:
    if os.path.exists(os.path.join(directory, "meson-info")):
        verify(directory, mode)
    else:
        configure(directory, mode, architecture)

    # Clear persistent build tracing so this run's command line controls the mask.
    # See library/commandline.md.
    if configured_trace(directory):
        subprocess.run(["meson", "configure", directory, "-Dtrace_categories="], cwd=ROOT, check=True)

    if mode == "test":
        subprocess.run(["ninja", "-C", directory, "-t", "clean", "UsbTest.img"], check=True)
    subprocess.run(["ninja", "-C", directory], check=True)
    if extra:
        # Not built by default, because it is the same bytes as the media beside it.
        subprocess.run(["ninja", "-C", directory, extra], check=True)
    verify(directory, mode)


def set_command_line(
    directory: str, architecture: str, command: list[str], line: str, medium: str = "Boot.disk"
) -> None:
    """Boot this run with `line` on the kernel command line.

    Neither machine needs a rebuild for it and neither carries it the same way. The virt board takes
    it from QEMU, which writes it into /chosen/bootargs in the devicetree it builds. The PC has no
    such channel: UEFI firmware boots a file rather than a command, so the line is written into a
    file on the EFI system partition of the boot disk the build just produced.

    Written every run, the empty line included. Nothing in the build knows the image was touched, so
    a line left behind by an earlier run would boot again with nothing saying so -- and the first
    symptom of a run that is quietly still tracing is a test that times out.
    """
    if architecture != "x86_64":
        command += ["-append", line]
        return

    disk = os.path.join(directory, medium)
    environment = dict(os.environ)
    # As tools/mkfatimage.py sets it: mtools otherwise refuses an image whose sector count is not a
    # whole number of tracks, which is true of every image whose size is a round number of bytes.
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


def set_memory(command: list[str], size: str) -> None:
    """Replaces the RAM the build configured with `size`, for this run only.

    Rewritten in place rather than appended, because a second -m is not reliably the one QEMU
    keeps. The build always writes one; its absence means qemu-command.txt was produced by
    something other than this tree's meson.build.
    """
    try:
        at = command.index("-m")
    except ValueError:
        raise SystemExit("The build's QEMU arguments name no -m, so there is nothing to replace.") from None

    command[at + 1] = size


def qemu_command(directory: str, hardware: bool, usb_image: bool = False) -> list[str]:
    name = "qemu-command-usb.txt" if usb_image else "qemu-command-hardware.txt" if hardware else "qemu-command.txt"
    path = os.path.join(directory, name)
    if not os.path.exists(path):
        raise SystemExit(
            path + " was not written: either QEMU was not found when this directory was configured, or this"
            " machine has no such device set. The single USB stick is the PC's, the virt board having no"
            " firmware that boots one."
        )

    with open(path, encoding="utf-8") as source:
        return source.read().splitlines()


def claim(directory: str):
    """Hold the build directory for one VM.

    Two QEMUs against the same raw images corrupt the data volume, and the first symptom is a
    boot that fails somewhere unrelated. The lock is the directory's, so the two modes and the two
    architectures are free to run at once.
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
            + os.path.basename(directory)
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
    require_vulkan: bool = False,
    stop_reason: str = "",
) -> int:
    """Run QEMU with nothing to look at, and say whether the system came up.

    Nothing ends on its own: the machine is started with -no-shutdown, and a system that boots keeps
    running. So this reads the debug console until it says one way or the other, and then stops the
    VM itself -- which is QEMU and not a shell around it, since the images stay open until the
    process holding them is gone.
    """
    success = SUCCESS[mode]
    process = subprocess.Popen(
        command,
        cwd=directory,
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
    failed_at = None

    # Set when the guest says it is about to stop itself, which it prints before it says the suite
    # passed -- so this is always decided before the success line can match. `stopping_at` is when
    # that wait began, and its presence is what says everything else has already passed.
    expect_stop = False
    stopping_at = None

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
                # Still reading the console, because the lines that say why a stop is taking its
                # time are printed while it is taken.
                if guest_stopped(qmp, stop_reason):
                    sys.stdout.flush()
                    print("\nThe system came up and stopped itself.", file=sys.stderr)
                    outcome = 0
                    break

                remaining = stopping_at + GUEST_STOP_SECONDS - time.monotonic()
                if remaining <= 0:
                    seen = sorted({held.get("event", "?") for held in qmp.events})
                    sys.stdout.flush()
                    print(
                        '\nThe guest did not stop itself with "'
                        + stop_reason
                        + '" within '
                        + str(int(GUEST_STOP_SECONDS))
                        + " seconds. QEMU reported: "
                        + (", ".join(seen) if seen else "nothing")
                        + ".",
                        file=sys.stderr,
                    )
                    break
            elif remaining <= 0:
                print("\nNothing said the system came up within " + str(int(timeout)) + " seconds.", file=sys.stderr)
                break

            if not selector.select(min(remaining, 1.0)):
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
                    # The console going is what a machine that stopped looks like from here. The
                    # event is still what decides it, so wait the rest of the time out for one.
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

            expect_stop = expect_stop or (STOP_MARKER in transcript)

            if failed_at is not None:
                continue

            if FAILURE.search(transcript):
                failed_at = time.monotonic()
                continue

            if success.search(transcript):
                if require_vulkan and "Vulkan presentation is ready." not in transcript:
                    print("\nThe guest did not verify Vulkan presentation.", file=sys.stderr)
                    break
                sys.stdout.flush()

                # A run that asked for a stop is not over until the machine stopped. Everything
                # the suite checks has passed by here; what is left to assert is the last step,
                # which nothing in the guest can report because the guest is gone.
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
    parser.add_argument("--debug", action="store_true", help="halt at reset with a gdb stub on :1234")
    parser.add_argument(
        "--graphics",
        choices=("auto", "cpu", "vulkan"),
        default="auto",
        help="select rendering at startup; vulkan requires verified hardware acceleration",
    )
    parser.add_argument(
        "--utm",
        default="/Applications/UTM.app",
        metavar="APP",
        help="UTM 5.0.5 bundle supplying the Mac Vulkan host runtime",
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
        "--usb",
        action="store_true",
        help="a USB drive to plug in by hand, and the QEMU monitor on a socket to plug it with",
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
        "--screenshot",
        metavar="PATH",
        help="write what the guest is displaying when the run ends. The kernel console draws"
        " pixels, so this is how to read it; needs --headless, which is where QMP is",
    )
    parser.add_argument("--timeout", type=float, default=300.0, help="how long a headless run waits (seconds)")
    parser.add_argument("--build-only", action="store_true", help="build, and do not start QEMU")
    parser.add_argument(
        "--trace",
        nargs="?",
        const="all",
        metavar="CATEGORIES",
        help="trace this run: boot with these categories (default: all) on the command line, then"
        " write trace.json and print a report of where the time went. See library/trace.md.",
    )
    arguments = parser.parse_args()

    if arguments.usb and arguments.headless:
        raise SystemExit(
            "--usb is for plugging a device in by hand, and --headless stops the machine as soon as it"
            " comes up. The headless test build plugs its own in, over QMP."
        )

    if arguments.usb_image and arguments.architecture != "x86_64":
        raise SystemExit("--usb-image is a PC boot medium; the virt board takes its kernel directly.")

    directory = build_directory(arguments.mode, arguments.architecture)
    prepare(directory, arguments.mode, arguments.architecture, "Desktop.usb" if arguments.usb_image else None)
    if arguments.build_only:
        return 0

    command = qemu_command(directory, arguments.hardware, arguments.usb_image)

    line = arguments.command_line

    # Before whatever --command-line said, so that an explicit log= still wins: the Loader takes the
    # last word of a kind. The product keeps warning and above, but what says it came up is an info
    # line, so a headless run that did not ask for a level would wait out its timeout on a system
    # that booted. The window shows the screen and needs no such thing.
    if arguments.headless and arguments.mode == "production":
        line = ("log=info " + line).strip()

    # After whatever --command-line said, so that the two together are not a contradiction: the
    # Loader takes the last word of a kind, and --trace is the more specific request.
    if arguments.trace:
        line = (line + " trace=" + arguments.trace).strip()
    line = (line + " graphics=" + arguments.graphics).strip()

    # How the suite ends, which only it reads. Passed on every run so that a value left over from an
    # earlier one cannot decide this one -- the same rule the whole line is written under.
    if arguments.mode == "test":
        line = (line + " power=" + (arguments.power if arguments.headless else "none")).strip()

    if arguments.memory:
        set_memory(command, arguments.memory)
    if arguments.headless:
        command += ["-display", "none"]
    if arguments.debug:
        command += ["-s", "-S"]
    if arguments.usb:
        monitor_port = MONITOR_PORTS[arguments.mode, arguments.architecture]
        command += usb_arguments(directory, monitor_port)
        announce(monitor_port)

    lock = claim(directory)
    try:
        set_command_line(
            directory, arguments.architecture, command, line, "Desktop.usb" if arguments.usb_image else "Boot.disk"
        )
        runtime = select_runtime(directory, arguments)
        temporary = tempfile.TemporaryDirectory(prefix="desktop-gpu-") if runtime else nullcontext(None)
        with temporary as private:
            environment = None
            if runtime:
                command = runtime.command(command, os.path.join(private, "spice.sock"))
                environment = runtime.environment()
            if runtime and not arguments.headless:
                result = interactive_utm(command, directory, runtime, private, environment)
            else:
                result = run_qemu(command, directory, arguments, environment)
    finally:
        lock.close()

    if arguments.trace:
        report(directory)

    return result


def report(directory: str) -> None:
    """Decodes the trace out of the console this run captured.

    Two outputs because they are read by different things. The report is ranked text, which is what
    somebody -- or something -- investigating a slowdown reads and can diff against another run;
    trace.json is for ui.perfetto.dev on the occasions a timeline is what is wanted.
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


def select_runtime(directory: str, arguments) -> Runtime | None:
    if arguments.graphics == "cpu":
        return None
    from pathlib import Path

    runtime = Runtime(directory, arguments.architecture, Path(arguments.utm))
    try:
        runtime.build(viewer=not arguments.headless)
        print(runtime.probe(), flush=True)
        return runtime
    except (Unavailable, OSError, subprocess.SubprocessError) as error:
        if arguments.graphics == "vulkan":
            raise SystemExit(f"Vulkan host unavailable: {error}") from error
        print(f"Using CPU graphics: {error}", file=sys.stderr)
        return None


def interactive_utm(
    command: list[str], directory: str, runtime: Runtime, private: str, environment: dict[str, str]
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
        viewer = subprocess.Popen(
            [str(runtime.viewer / "Contents/MacOS/DesktopViewer"), socket_path], env=environment, start_new_session=True
        )
        while viewer.poll() is None and process.poll() is None:
            time.sleep(0.05)
        return process.returncode if process.returncode is not None else viewer.returncode
    finally:
        if viewer:
            stop(viewer)
        stop(process)


def run_qemu(command: list[str], directory: str, arguments, environment=None) -> int:
    if not arguments.headless:
        return subprocess.run(command, cwd=directory, check=False, env=environment).returncode

    log = os.path.join(directory, "run.log")

    # The test build plugs its own USB device in over QMP, and a screenshot is taken through it, so
    # either wants a socket only this run can reach.
    if arguments.mode == "test" or arguments.screenshot:
        with tempfile.TemporaryDirectory(prefix="desktop-qmp-") as private:
            qmp_path = os.path.join(private, "qmp.sock")
            if arguments.mode == "test":
                command += [
                    "-blockdev",
                    "driver=file,node-name=usbfile,filename=" + os.path.join(directory, "UsbTest.img"),
                    "-blockdev",
                    "driver=raw,node-name=usbtest,file=usbfile",
                    "-device",
                    "usb-storage,id=usb-root,bus=xhci.0,port=1,drive=usbtest",
                ]

            command += ["-qmp", "unix:" + qmp_path + ",server=on,wait=off"]
            return watch(
                command,
                directory,
                arguments.mode,
                arguments.timeout,
                log,
                qmp_path,
                arguments.screenshot or "",
                environment,
                arguments.graphics == "vulkan",
                GUEST_STOP_REASONS[arguments.power],
            )

    return watch(
        command,
        directory,
        arguments.mode,
        arguments.timeout,
        log,
        environment=environment,
        require_vulkan=arguments.graphics == "vulkan",
    )


if __name__ == "__main__":
    sys.exit(main())
