#!/usr/bin/env python3
"""Debugs a program running on DesktopOS from this machine, with lldb connected to lldb-server there, or opens a
minidump the crash reporter wrote.

    tools/lldb.py aarch64 TestSuite        lldb-server on localhost:1234, as run.py --forward 1234 reaches it
    tools/lldb.py x86_64 Settings --connect 192.168.1.20:1234
    tools/lldb.py aarch64 --dump           the newest minidump on the last run's user volume
    tools/lldb.py aarch64 --dump 2026-11-02-101500-Shell-42.dmp
    tools/lldb.py aarch64 --dump ~/Downloads/2026-11-02-101500-Shell-42.dmp

Start the program under the server on the DesktopOS machine first, from a Terminal there:

    lldb-server gdbserver *:1234 -- /Desktop/Apps/Settings

The server stops the program before its first instruction and waits for this.

The lldb run is the one tools/toolchain.py builds from the toolchain's LLVM revision with DesktopOS's patches
(`tools/toolchain.py lldb`), which knows the desktopos OS, or the machine's own until that is built.

lldb is given the build's stripped objects, from a tree shaped like the system's install: its Desktop/Apps and
Desktop/Libraries, under build/<arch>/debug-root, hold links to each program and library the build linked, and to the
debug file beside it, which the object's GNU debug link names. A program or library with both a production build and a
test build keeps the latter under the name it installs as in a tree of its own, debug-root/test, which --mode test
chooses. Nothing there is copied, so the tree is current as soon as the build is. The server names the loaded libraries
by their paths on the machine, which lldb maps into the tree. lldb runs in the repository, since the debug files name
sources relative to it (building.md#file-names). See ports/lldb/README.md.

A minidump is read from a file on this machine, or by name from /State/CrashReporter on the user volume of a run in
QEMU (out/<arch>/<mode>/Data.img), which is copied to out/<arch>/<mode>/crashes first. Its objects are found in both
trees, by name, and used only if their build IDs are the ones that ran. See services/crashreporter.md."""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from layout import ARCHITECTURES, MODES, ROOT, build_directory, output_directory
from mkdesktopfs import DEFAULT_PARTITION_OFFSET, MAGIC, TYPE_DIRECTORY, TYPE_FILE, Volume, fold

import toolchain

# Where the crash reporter keeps its reports, on the user volume. The volume is /User on the machine.
CRASHES = "/State/CrashReporter"

# Build outputs that are not what the system installs: the SDK fixtures' builds and lldb-server's own CMake build.
# How a program built both ways names its test build; see trap_sanitizer_flags in meson.build.
TEST_BUILD_PREFIX = "test-"

SKIPPED = {"sdk-fixtures", "lldb", "debug-root", "rust-fixtures", "libc-test"}


def link(target: str, link_path: str) -> None:
    if os.path.islink(link_path) and os.readlink(link_path) == target:
        return
    if os.path.lexists(link_path):
        os.unlink(link_path)
    os.symlink(target, link_path)


def make_debug_root(build: str) -> str:
    """Links every object with a debug file into <build>/debug-root, by its installed directory."""
    build = os.path.abspath(build)
    root = os.path.join(build, "debug-root")
    found: dict[str, tuple[str, str]] = {}
    for directory, subdirectories, names in os.walk(build):
        if directory == build:
            subdirectories[:] = [name for name in subdirectories if name not in SKIPPED]
        for name in names:
            if not name.endswith(".dbg"):
                continue
            stripped = os.path.join(directory, name[: -len(".dbg")])
            if not os.path.isfile(stripped):
                continue
            object_name = os.path.basename(stripped)
            # A test build of a program that also has a production build goes in a tree of its own.
            tree = "."
            if object_name.startswith(TEST_BUILD_PREFIX):
                object_name = object_name[len(TEST_BUILD_PREFIX) :]
                tree = "test"
            # A library's name has .so in it; everything else is a program.
            installed = "Libraries" if ".so" in object_name else "Apps"
            found.setdefault(os.path.join(tree, installed, object_name), (stripped, stripped + ".dbg"))

    for installed, (stripped, debug) in found.items():
        tree, installed = installed.split(os.sep, 1)
        destination = os.path.join(root, tree, "Desktop", installed)
        os.makedirs(os.path.dirname(destination), exist_ok=True)
        link(stripped, destination)
        link(debug, destination + ".dbg")
    return root


def choose_lldb() -> list[str]:
    """The toolchain's lldb if it is built, warning when it is behind its source, and the machine's own otherwise."""
    program = toolchain.lldb_host_program()
    if os.path.exists(program):
        reason = toolchain.lldb_host_stale_reason()
        if reason:
            print(f"{reason}\nBuild it again with:  tools/toolchain.py lldb", file=sys.stderr)
        return [program]
    print(
        "Using this machine's own lldb, which does not know DesktopOS. Build the toolchain's with:"
        "  tools/toolchain.py lldb",
        file=sys.stderr,
    )
    return [shutil.which("xcrun") or "xcrun", "lldb"] if sys.platform == "darwin" else ["lldb"]


def dumps_on(volume: Volume) -> dict[str, int]:
    """The minidumps in CRASHES on `volume`, by name, each with its object number."""
    number = 2
    for part in CRASHES.strip("/").split("/"):
        found = [
            obj for name, obj, kind, _ in volume.entries(number) if fold(name) == fold(part) and kind == TYPE_DIRECTORY
        ]
        if not found:
            return {}
        number = found[0]
    return {name: obj for name, obj, kind, _ in volume.entries(number) if kind == TYPE_FILE and name.endswith(".dmp")}


def fetch_dump(architecture: str, mode: str | None, wanted: str) -> str | None:
    """A minidump on this machine: `wanted` itself if it is a file, or the one of that name, or the newest, on the user
    volume of the newest run in QEMU, or of `mode`'s."""
    if wanted != "newest" and os.path.isfile(wanted):
        return os.path.abspath(wanted)

    images = [os.path.join(output_directory(architecture, each), "Data.img") for each in ((mode,) if mode else MODES)]
    images = sorted((path for path in images if os.path.isfile(path)), key=os.path.getmtime, reverse=True)
    if not images:
        print(f"No run of {architecture} has left a user volume in out/{architecture}.", file=sys.stderr)
        return None

    with open(images[0], "rb") as file:
        data = file.read()
    # A disk with the volume at the offset mkdesktopfs gives one, or the volume alone.
    if data[:8] != MAGIC and len(data) > DEFAULT_PARTITION_OFFSET:
        data = data[DEFAULT_PARTITION_OFFSET:]
    volume = Volume(data)
    dumps = dumps_on(volume)
    if not dumps:
        print(f"{os.path.relpath(images[0], ROOT)} holds no minidumps in {CRASHES}.", file=sys.stderr)
        return None
    # Names start with when the crash happened, so the newest sorts last.
    name = max(dumps) if wanted == "newest" else os.path.basename(wanted)
    if name not in dumps:
        print(f"{os.path.relpath(images[0], ROOT)} has no {name} in {CRASHES}.", file=sys.stderr)
        return None

    copied = os.path.join(os.path.dirname(images[0]), "crashes", name)
    os.makedirs(os.path.dirname(copied), exist_ok=True)
    with open(copied, "wb") as file:
        file.write(volume.read(volume.header(dumps[name])))
    print(f"{name}, from {os.path.relpath(images[0], ROOT)}", file=sys.stderr)
    return copied


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("architecture", choices=ARCHITECTURES)
    parser.add_argument("program", nargs="?", help="the program lldb-server started, by its name in /Desktop/Apps")
    parser.add_argument("--connect", default="localhost:1234", metavar="HOST:PORT", help="where lldb-server listens")
    parser.add_argument(
        "--dump",
        nargs="?",
        const="newest",
        metavar="FILE",
        help="open a minidump: a file here, or a name in the user volume's reports, the newest if none is given",
    )
    parser.add_argument(
        "--mode",
        choices=MODES,
        help="with --dump, whose user volume to read (default: the newer); otherwise, test for a program's test build",
    )
    parser.add_argument(
        "--lldb", default=None, help="the lldb to run (default: the toolchain's if built, else the machine's own)"
    )
    options = parser.parse_args()
    if bool(options.program) == bool(options.dump):
        parser.error("name a program to debug, or --dump")

    build = build_directory(options.architecture)
    if not os.path.isdir(build):
        print(f"{os.path.relpath(build, ROOT)} has not been built.", file=sys.stderr)
        return 1
    root = make_debug_root(build)
    lldb = (
        [os.path.abspath(options.lldb) if os.sep in options.lldb else options.lldb] if options.lldb else choose_lldb()
    )

    if options.dump:
        dump = fetch_dump(options.architecture, options.mode, options.dump)
        if not dump:
            return 1
        # The dump names each object by its path on the machine; lldb looks for a file of that name in each of
        # these directories, and takes it only if its build ID is the one the dump records.
        trees = (
            *(os.path.join(root, "test", "Desktop", each) for each in ("Apps", "Libraries")),
            *(os.path.join(root, "Desktop", each) for each in ("Apps", "Libraries")),
        )
        directories = " ".join(trees)
        commands = [
            f"settings set target.exec-search-paths {directories}",
            f"target create --core {dump}",
            "thread backtrace all",
        ]
        arguments = [*lldb]
        for command in commands:
            arguments += ["-o", command]
        return subprocess.run(arguments, cwd=ROOT).returncode

    testing = options.mode == "test"
    program = os.path.join(root, "Desktop", "Apps", options.program)
    if testing:
        checked = os.path.join(root, "test", "Desktop", "Apps", options.program)
        if os.path.exists(checked):
            program = checked
    if not os.path.exists(program):
        print(f"{options.program} is not a program {os.path.relpath(build, ROOT)} built.", file=sys.stderr)
        return 1

    # The objects say nothing of the system they are for, so the toolchain's lldb is told, which makes
    # it choose its loader for DesktopOS: the one that places the program by its entry point. Xcode's
    # knows no such system, and leaves a position-independent program where it was linked.
    knows = lldb == [toolchain.lldb_host_program()]
    arch = f"--arch {options.architecture}-unknown-desktopos " if knows else ""
    commands = [
        f"target create {arch}{program}",
        *([f"target modules search-paths add /Desktop {os.path.join(root, 'test', 'Desktop')}"] if testing else []),
        f"target modules search-paths add /Desktop {os.path.join(root, 'Desktop')}",
        f"gdb-remote {options.connect}",
    ]
    arguments = [*lldb]
    for command in commands:
        arguments += ["-o", command]
    return subprocess.run(arguments, cwd=ROOT).returncode


if __name__ == "__main__":
    sys.exit(main())
