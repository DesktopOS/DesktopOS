#!/usr/bin/env python3
"""Build one mode for one architecture and boot it under QEMU.

Two modes, one directory each, so that switching between them is not a reconfigure of the same
tree:

    test         DBG is defined, and what boots is the test suite, which starts a shell once it
                 has passed.  build-<arch>
    production   No DBG, and what boots is the shell.                build-<arch>-production

The directory is configured if it does not exist yet, built, and then run from the QEMU command
line the build wrote out (qemu-command.txt), so the machine, its devices and its disks are the ones
meson.build decided and not a second copy of them kept here.

--headless is what makes this runnable by something that is not a person: no window, the debug
console captured, and an exit code that says whether the system came up -- a plain run opens a
window and never ends, because that is what a computer does.

--command-line is what the boot loader hands the kernel, which every process can read and which
the Loader gives meaning to. It is a property of the run rather than of the build: no rebuild, and
whatever an earlier run asked for is gone. See library/commandline.md.

--usb is for plugging a USB device in by hand while the system is running. QEMU has no user
interface for that: the monitor is the only way in, and it has to be a socket, because the debug
console is already on stdio. So the flag adds a drive that is not plugged into anything, and the
monitor to plug it with.
"""

from __future__ import annotations

import argparse
import errno
import fcntl
import json
import os
import re
import selectors
import socket
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

MODES = ("test", "production")
ARCHITECTURES = ("x86_64", "aarch64")

# What a headless run watches the debug console for. The test build says so itself; the product has
# nothing to say beyond the loader's line that what it boots is running.
SUCCESS = {
    "test": re.compile(r"All system tests passed\."),
    "production": re.compile(r"\bis running\."),
}

# And what says it did not, in either build: a suite that failed, a program the loader could not
# start, and the panic screen, which is what a panic prints when DBG is not defined to print more.
FAILURE = re.compile(r"failed with \d+ failed check|could not be started|has encountered a problem")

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

# The line in binaries/boot/grub/grub.cfg that hands the kernel over. What follows the kernel's path
# on it is the command line, and that is the whole of what this file has to know about GRUB.
GRUB_KERNEL = re.compile(r"^(\s*multiboot2\s+\S+).*$", re.MULTILINE)


HOTPLUG_MARKERS = (
    "USB-HOTPLUG remove-root",
    "USB-HOTPLUG add-nested",
    "USB-HOTPLUG remove-nested",
    "USB-HOTPLUG reinsert-nested",
    "USB-HOTPLUG complete",
)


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


def hotplug(qmp: Qmp, marker: str) -> None:
    if marker == HOTPLUG_MARKERS[0]:
        qmp.unplug("usb-root")
    elif marker == HOTPLUG_MARKERS[1]:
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
    elif marker == HOTPLUG_MARKERS[2]:
        qmp.unplug("usb-hot")
    elif marker == HOTPLUG_MARKERS[3]:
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


def prepare(directory: str, mode: str, architecture: str) -> None:
    if os.path.exists(os.path.join(directory, "meson-info")):
        verify(directory, mode)
    else:
        configure(directory, mode, architecture)

    # What is traced used to be baked into Boot.json, so asking for something else was a reconfigure
    # and a rebuild of the boot archive and both disk images. It is a word on the kernel command line
    # now, which costs neither -- see library/commandline.md. The option is still there for an
    # install that should trace wherever it boots, and clearing it here is for a directory configured
    # before the line existed: it would otherwise stay set and trace every run with nothing saying
    # why.
    if configured_trace(directory):
        subprocess.run(["meson", "configure", directory, "-Dtrace_categories="], cwd=ROOT, check=True)

    if mode == "test":
        subprocess.run(["ninja", "-C", directory, "-t", "clean", "UsbTest.img"], check=True)
    subprocess.run(["ninja", "-C", directory], check=True)
    verify(directory, mode)


def set_command_line(directory: str, architecture: str, command: list[str], line: str) -> None:
    """Boot this run with `line` on the kernel command line.

    Neither machine needs a rebuild for it and neither carries it the same way. The virt board takes
    it from QEMU, which writes it into /chosen/bootargs in the devicetree it builds. The PC has no
    such channel: its command line is what GRUB puts after the kernel's path, so grub.cfg is
    rewritten inside the boot disk the build just produced.

    Written every run, the empty line included. Nothing in the build knows the image was touched, so
    a line left behind by an earlier run would boot again with nothing saying so -- and the first
    symptom of a run that is quietly still tracing is a test that times out.
    """
    if architecture != "x86_64":
        command += ["-append", line]
        return

    with open(os.path.join(ROOT, "binaries", "boot", "grub", "grub.cfg"), encoding="utf-8") as source:
        configuration = GRUB_KERNEL.sub(lambda match: (match.group(1) + " " + line).rstrip(), source.read(), count=1)

    disk = os.path.join(directory, "Boot.disk")
    environment = dict(os.environ)
    # As tools/mkfatimage.py sets it: mtools otherwise refuses an image whose sector count is not a
    # whole number of tracks, which is true of every image whose size is a round number of bytes.
    environment["MTOOLS_SKIP_CHECK"] = "1"

    result = subprocess.run(
        ["mcopy", "-o", "-i", f"{disk}@@{BOOT_PARTITION_OFFSET:d}", "-", "::/boot/grub/grub.cfg"],
        input=configuration.encode("utf-8"),
        env=environment,
        capture_output=True,
    )
    if result.returncode != 0:
        sys.stderr.write(result.stderr.decode(errors="replace"))
        raise SystemExit("The command line could not be written into " + disk + ".")


def qemu_command(directory: str) -> list[str]:
    path = os.path.join(directory, "qemu-command.txt")
    if not os.path.exists(path):
        raise SystemExit(path + " was not written, which means QEMU was not found when this directory was configured.")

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


def watch(command: list[str], directory: str, mode: str, timeout: float, log: str, qmp_path: str = "") -> int:
    """Run QEMU with nothing to look at, and say whether the system came up.

    Nothing ends on its own: the machine is started with -no-shutdown, and a system that boots keeps
    running. So this reads the debug console until it says one way or the other, and then stops the
    VM itself -- which is QEMU and not a shell around it, since the images stay open until the
    process holding them is gone.
    """
    success = SUCCESS[mode]
    process = subprocess.Popen(command, cwd=directory, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    deadline = time.monotonic() + timeout
    transcript = ""
    outcome = 1
    qmp = None
    next_hotplug_marker = 0

    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)

    try:
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                print("\nNothing said the system came up within " + str(int(timeout)) + " seconds.", file=sys.stderr)
                break

            if not selector.select(min(remaining, 1.0)):
                if process.poll() is not None:
                    print("\nQEMU exited before the system came up.", file=sys.stderr)
                    break
                continue

            data = os.read(process.stdout.fileno(), 65536)
            if not data:
                print("\nThe debug console ended before the system came up.", file=sys.stderr)
                break

            text = data.decode("utf-8", "replace")
            sys.stdout.write(text)
            sys.stdout.flush()
            transcript += text

            while (
                qmp_path
                and next_hotplug_marker < len(HOTPLUG_MARKERS)
                and HOTPLUG_MARKERS[next_hotplug_marker] in transcript
            ):
                marker = HOTPLUG_MARKERS[next_hotplug_marker]
                if qmp is None:
                    qmp = Qmp(qmp_path, deadline)
                hotplug(qmp, marker)
                next_hotplug_marker += 1

            if FAILURE.search(transcript):
                sys.stdout.flush()
                print("\nThe boot failed. The lines above say where.", file=sys.stderr)
                break

            if success.search(transcript):
                sys.stdout.flush()
                print("\nThe system came up.", file=sys.stderr)
                outcome = 0
                break
    finally:
        selector.close()
        if qmp is not None:
            qmp.close()
        stop(process)
        with open(log, "w", encoding="utf-8") as into:
            into.write(transcript)
        print("The console is in " + log + ".", file=sys.stderr)

    return outcome


def stop(process: subprocess.Popen) -> None:
    if process.poll() is not None:
        return

    process.terminate()
    try:
        process.wait(timeout=10)
    except subprocess.TimeoutExpired:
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
        "--usb",
        action="store_true",
        help="a USB drive to plug in by hand, and the QEMU monitor on a socket to plug it with",
    )
    parser.add_argument(
        "--command-line",
        default="",
        metavar="WORDS",
        help="what the boot loader hands the kernel, which every process can read and which the"
        " Loader gives meaning to. See library/commandline.md.",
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
    parser.add_argument(
        "--compress",
        choices=["on", "off"],
        help="whether the machine compresses anonymous memory when it runs short. Absent leaves the"
        " kernel's own answer, which is on. Its use is running the same workload both ways and"
        " comparing: see kernel/memory/compression.md.",
    )
    arguments = parser.parse_args()

    if arguments.usb and arguments.headless:
        raise SystemExit(
            "--usb is for plugging a device in by hand, and --headless stops the machine as soon as it"
            " comes up. The headless test build plugs its own in, over QMP."
        )

    directory = build_directory(arguments.mode, arguments.architecture)
    prepare(directory, arguments.mode, arguments.architecture)
    if arguments.build_only:
        return 0

    command = qemu_command(directory)

    # After whatever --command-line said, so that the two together are not a contradiction: the
    # Loader takes the last word of a kind, and --trace is the more specific request.
    line = arguments.command_line
    if arguments.trace:
        line = (line + " trace=" + arguments.trace).strip()
    if arguments.compress:
        line = (line + " compress=" + arguments.compress).strip()

    set_command_line(directory, arguments.architecture, command, line)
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
        result = run_qemu(command, directory, arguments)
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


def run_qemu(command: list[str], directory: str, arguments) -> int:
    if not arguments.headless:
        return subprocess.run(command, cwd=directory, check=False).returncode

    log = os.path.join(directory, "run.log")

    # The test build plugs its own USB device in, over QMP, which needs a socket only this run can
    # reach.
    if arguments.mode == "test":
        with tempfile.TemporaryDirectory(prefix="desktop-qmp-") as private:
            qmp_path = os.path.join(private, "qmp.sock")
            command += [
                "-blockdev",
                "driver=file,node-name=usbfile,filename=" + os.path.join(directory, "UsbTest.img"),
                "-blockdev",
                "driver=raw,node-name=usbtest,file=usbfile",
                "-device",
                "usb-storage,id=usb-root,bus=xhci.0,port=1,drive=usbtest",
                "-qmp",
                "unix:" + qmp_path + ",server=on,wait=off",
            ]
            return watch(command, directory, arguments.mode, arguments.timeout, log, qmp_path)

    return watch(command, directory, arguments.mode, arguments.timeout, log)


if __name__ == "__main__":
    sys.exit(main())
