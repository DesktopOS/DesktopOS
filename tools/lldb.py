#!/usr/bin/env python3
"""Debugs a program running on DesktopOS from this machine, with lldb connected to lldb-server there.

    tools/lldb.py test aarch64 TestSuite        lldb-server on localhost:1234, as run.py --forward 1234 reaches it
    tools/lldb.py production x86_64 Settings --connect 192.168.1.20:1234

Start the program under the server on the DesktopOS machine first, from a Terminal there:

    lldb-server gdbserver *:1234 -- /Desktop/Apps/Settings

The server stops the program before its first instruction and waits for this.

The lldb run is the one tools/toolchain.py builds from the toolchain's LLVM revision with DesktopOS's patches
(`tools/toolchain.py lldb`), which knows the desktopos OS, or Xcode's until that is built.

lldb is given the build's stripped objects, from a tree shaped like the system's install: its Desktop/Apps and
Desktop/Libraries, under <build>/debug-root, hold links to each program and library the build linked, and to the debug
file beside it, which the object's GNU debug link names. Nothing there is copied, so the tree is current as soon as
the build is. The server names the loaded libraries by their paths on the machine, which lldb maps into the tree. See
ports/lldb/README.md."""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import toolchain

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Build outputs that are not what the system installs: the SDK's copies of the libraries, the SDK fixtures' builds,
# and lldb-server's own CMake build.
SKIPPED = {"sdk", "sdk-fixtures", "lldb", "debug-root", "rust-fixtures", "libc-test"}


def build_directory(mode: str, architecture: str) -> str:
    name = f"build-{architecture}" + ("-production" if mode == "production" else "")
    return os.path.join(ROOT, name)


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
            # A library's name has .so in it; everything else is a program.
            installed = "Libraries" if ".so" in object_name else "Apps"
            found.setdefault(os.path.join(installed, object_name), (stripped, stripped + ".dbg"))

    for installed, (stripped, debug) in found.items():
        destination = os.path.join(root, "Desktop", installed)
        os.makedirs(os.path.dirname(destination), exist_ok=True)
        link(stripped, destination)
        link(debug, destination + ".dbg")
    return root


def choose_lldb() -> list[str]:
    """The toolchain's lldb if it is built, warning when it is behind its source, and Xcode's otherwise."""
    program = toolchain.lldb_host_program()
    if os.path.exists(program):
        reason = toolchain.lldb_host_stale_reason()
        if reason:
            print(f"{reason}\nBuild it again with:  tools/toolchain.py lldb", file=sys.stderr)
        return [program]
    print(
        "Using Xcode's lldb, which does not know DesktopOS. Build the toolchain's with:  tools/toolchain.py lldb",
        file=sys.stderr,
    )
    return [shutil.which("xcrun") or "xcrun", "lldb"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("mode", choices=("test", "production"), help="which build the machine runs")
    parser.add_argument("architecture", choices=("aarch64", "x86_64"))
    parser.add_argument("program", help="the program lldb-server started, by its name in /Desktop/Apps")
    parser.add_argument("--connect", default="localhost:1234", metavar="HOST:PORT", help="where lldb-server listens")
    parser.add_argument(
        "--lldb", default=None, help="the lldb to run (default: the toolchain's if built, else Xcode's through xcrun)"
    )
    options = parser.parse_args()

    build = build_directory(options.mode, options.architecture)
    if not os.path.isdir(build):
        print(f"{os.path.relpath(build, ROOT)} has not been built.", file=sys.stderr)
        return 1
    root = make_debug_root(build)
    program = os.path.join(root, "Desktop", "Apps", options.program)
    if not os.path.exists(program):
        print(f"{options.program} is not a program {os.path.relpath(build, ROOT)} built.", file=sys.stderr)
        return 1

    lldb = [options.lldb] if options.lldb else choose_lldb()
    commands = [
        f"target create {program}",
        f"target modules search-paths add /Desktop {os.path.join(root, 'Desktop')}",
        f"gdb-remote {options.connect}",
    ]
    arguments = [*lldb]
    for command in commands:
        arguments += ["-o", command]
    return subprocess.run(arguments).returncode


if __name__ == "__main__":
    sys.exit(main())
