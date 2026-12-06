"""Where the build keeps its work and where it puts what it makes; see building.md#the-build-directories.

build/<arch>/            one Meson build per architecture, holding both modes
build/toolchain/         the compiler, linker, debugger and Rust that tools/toolchain.py builds
out/<arch>/sdk/          the SDK, the same for both modes
out/<arch>/<mode>/       a mode's media, the volumes QEMU writes, and the runs' logs"""

from __future__ import annotations

import os

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
OUT = os.path.join(ROOT, "out")

MODES = ("test", "production")
ARCHITECTURES = ("x86_64", "aarch64")


def build_directory(architecture: str) -> str:
    return os.path.join(BUILD, architecture)


def output_directory(architecture: str, mode: str) -> str:
    return os.path.join(OUT, architecture, mode)


def sdk_directory(architecture: str) -> str:
    return os.path.join(OUT, architecture, "sdk")


def target(mode: str, name: str) -> str:
    """The Ninja target that stages `name` for `mode`: system for the media every run uses, disk for the two disks a
    virtual machine is given, or usb, ramdisk or netboot for the PC's other boot media, which are not built by default.
    A file the build makes for a mode is named the same way, such as production-System.disk.
    """
    return f"{mode}-{name}"
