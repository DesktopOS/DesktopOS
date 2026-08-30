#!/usr/bin/env python3
"""Boot the disks under QEMU with a gdb stub, and announce when it is listening.

QEMU prints nothing when its gdb stub comes up, so a VS Code background task has
no reliable "ready" signal to match on -- and starting the debugger too early
fails to connect. This script starts QEMU halted (-S) with the stub on :1234,
polls the port until it actually accepts connections, prints a marker line, then
streams QEMU's output until it exits.

The marker is what .vscode/tasks.json matches with its background endsPattern,
so F5 attaches only once the stub is genuinely up.
"""

from __future__ import annotations

import argparse
import os
import signal
import socket
import subprocess
import sys
import time

READY_MARKER = "GDB stub listening"


def wait_for_port(host: str, port: int, process: subprocess.Popen, timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if process.poll() is not None:
            return False
        try:
            with socket.create_connection((host, port), timeout=0.25):
                return True
        except OSError:
            time.sleep(0.1)
    return False


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default="qemu-system-x86_64")
    parser.add_argument("--boot", required=True, help="the disk GRUB is on")
    parser.add_argument("--volume", help="the system install")
    parser.add_argument("--scratch", help="the writable volume")
    parser.add_argument("--memory", default="512")
    parser.add_argument(
        "--disk",
        help="the pattern disk to attach beside it; without one there is one block device fewer",
    )
    parser.add_argument("--port", type=int, default=1234)
    parser.add_argument(
        "--no-wait",
        action="store_true",
        help="let the kernel run immediately instead of halting at reset",
    )
    parser.add_argument("--timeout", type=float, default=30.0)
    parser.add_argument("extra", nargs="*", help="extra QEMU arguments")
    options = parser.parse_args()

    if not os.path.isfile(options.boot):
        sys.stderr.write(
            f"qemu-debug: {options.boot} not found -- build it first with:\n    meson compile -C build-x86_64 disk\n"
        )
        return 1

    # The same machine meson.build's "run" target builds, which this used to
    # differ from: without -M q35 there is no MCFG and so no PCI configuration
    # space a user mode bus driver can reach, and QEMU's default qemu64 stops
    # short of the SSSE3 that -march=core2 entitles the build to emit. Debugging
    # a machine the project cannot run on is worse than not debugging.
    #
    # fmt: off
    # Kept as flag/value pairs -- one QEMU option per line reads far better than
    # the one-token-per-line the formatter would otherwise produce here.
    command = [
        options.qemu,
        "-M", "q35",
        "-cpu", "core2duo",
        "-smp", "4",
        "-m", options.memory,
        # Where the kernel talks -- see kernel/machine/pc/debugcon.cpp. The
        # 16550 is left in place though nothing drives it, because ACPI still
        # describes it and the device table is one device poorer without it.
        "-debugcon", "stdio",
        "-device", "virtio-rng-pci",
        # The boot disk: GRUB lives in its first sectors and reads its configuration off the FAT
        # partition, which is the same thing a PC booting this off a stick does.
        "-drive", "if=none,format=raw,id=boot0,file=" + options.boot,
        "-device", "virtio-blk-pci,drive=boot0,bootindex=0",
        "-no-reboot",
        "-gdb", f"tcp::{options.port:d}",
    ]

    # Each of the others on a drive of its own, in the order meson.build's "run" target attaches
    # them. Without the volumes there is no system install to mount and the boot stops at the
    # namespace, which is a long way to go to debug the wrong thing.
    for name, path in (("volume0", options.volume), ("scratch0", options.scratch), ("disk0", options.disk)):
        if path:
            command += [
                "-drive", f"if=none,format=raw,id={name},file=" + path,
                "-device", f"virtio-blk-pci,drive={name}",
            ]
    # fmt: on
    if not options.no_wait:
        command.append("-S")
    command += options.extra

    process = subprocess.Popen(command)

    def terminate_qemu(signum, frame):
        """Forward SIGTERM/SIGINT (e.g. VS Code stopping the task) to QEMU."""
        del frame  # part of the handler signature, unused
        sys.stderr.write(f"qemu-debug: signal {signum:d}, stopping QEMU\n")
        process.terminate()

    signal.signal(signal.SIGTERM, terminate_qemu)
    signal.signal(signal.SIGINT, terminate_qemu)

    if wait_for_port("127.0.0.1", options.port, process, options.timeout):
        # Matched by the background problemMatcher in .vscode/tasks.json.
        print(f"{READY_MARKER} on localhost:{options.port:d}", flush=True)
    else:
        if process.poll() is None:
            sys.stderr.write(f"qemu-debug: stub did not come up within {options.timeout:.0f}s\n")
            process.terminate()
        else:
            sys.stderr.write(f"qemu-debug: QEMU exited early ({process.returncode:d})\n")

    return process.wait()


if __name__ == "__main__":
    sys.exit(main())
