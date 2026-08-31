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
"""

from __future__ import annotations

import argparse
import errno
import fcntl
import json
import os
import re
import selectors
import subprocess
import sys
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


def prepare(directory: str, mode: str, architecture: str) -> None:
    if os.path.exists(os.path.join(directory, "meson-info")):
        verify(directory, mode)
    else:
        configure(directory, mode, architecture)

    subprocess.run(["ninja", "-C", directory], check=True)
    verify(directory, mode)


def qemu_command(directory: str) -> list[str]:
    path = os.path.join(directory, "qemu-command.txt")
    if not os.path.exists(path):
        raise SystemExit(path + " was not written, which means QEMU was not found when this directory was configured.")

    with open(path, encoding="utf-8") as source:
        return source.read().splitlines()


def claim(directory: str):
    """Hold the build directory for one VM.

    Two QEMUs against the same raw images corrupt the scratch volume, and the first symptom is a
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
            + ". Two of them share the volume images and corrupt the scratch volume."
        ) from error

    return lock


def watch(command: list[str], directory: str, mode: str, timeout: float, log: str) -> int:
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
    parser.add_argument("--timeout", type=float, default=300.0, help="how long a headless run waits (seconds)")
    parser.add_argument("--build-only", action="store_true", help="build, and do not start QEMU")
    arguments = parser.parse_args()

    directory = build_directory(arguments.mode, arguments.architecture)
    prepare(directory, arguments.mode, arguments.architecture)
    if arguments.build_only:
        return 0

    command = qemu_command(directory)
    if arguments.headless:
        command += ["-display", "none"]
    if arguments.debug:
        command += ["-s", "-S"]

    lock = claim(directory)
    try:
        if arguments.headless:
            return watch(command, directory, arguments.mode, arguments.timeout, os.path.join(directory, "run.log"))

        return subprocess.run(command, cwd=directory, check=False).returncode
    finally:
        lock.close()


if __name__ == "__main__":
    sys.exit(main())
