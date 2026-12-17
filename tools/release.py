#!/usr/bin/env python3
"""Build and package a release of DesktopOS from a clean checkout. It publishes nothing: it ends by printing the
commands that would.

    tools/release.py              the release version.txt names, into out/release/<version>
    tools/release.py --trial      any commit, named by its hash, for trying the packaging; never published

A release is cut from a commit whose version.txt names it (building.md#releases; `tools/version.py --today` gives
the name of one cut now), and is tagged with that name only once what this packaged has been tried, as the last
step before publishing: the tag at another commit, or a version with +dev, is refused. So the files that were tried
are the files published.

Both architectures' production media are built, as tools/run.py builds them, and taken from the build directories
rather than out/, where runs change the data volume. They are checked with tools/releasecheck.py before anything is
packaged, and the release is refused if it finds anything. The release is:

    DesktopOS-<name>-x86_64.img.xz      the PC's boot stick, Desktop.usb: written to a USB stick, it boots a PC through
                                        its UEFI firmware, with Secure Boot off
    DesktopOS-<name>-x86_64-vm.tar.xz   a virtual machine's two disks, System.qcow2 and User.qcow2, and run.sh, which
                                        boots them in QEMU with virtio devices
    DesktopOS-<name>-aarch64.zip        DesktopOS.utm, a virtual machine UTM opens on an Apple silicon Mac, and run.sh,
                                        which boots the same files in QEMU on the virt board
    SHA256SUMS

A virtual machine's system disk (System.disk) holds the boot partition and the system volume, and its user disk
(User.disk) the data volume alone, so that a later release can replace the one and keep the other: each package's
update.sh copies its system into an earlier copy of the machine and leaves that copy's user disk as it was. Each data
volume takes the rest of its disk at its first boot (services/storage.md#a-first-boot): the stick it is written to,
and the virtual machines' 64 GB user disks, which the qcow2 images hold sparsely.

The QEMU commands are the build's own for its two-disk virtio machine (qemu-command-release.txt), with 4 GB of memory,
without the display and stop-at-exit options tools/run.py uses, and with the accelerator and the processor chosen
where the script runs: the host's processor under HVF on a Mac or KVM on Linux where /dev/kvm is open, and otherwise
an emulated one under TCG. The x86_64 script takes the UEFI firmware QEMU installs with itself, as Homebrew's QEMU
does, or else a Linux distribution's OVMF package at its usual path. That script gives the guest a Venus GPU, shown in
QEMU's SDL window drawn with OpenGL, where it finds Linux 6.13 or later and a QEMU with virtio-gpu-gl-pci and SDL;
`--gpu` and `--no-gpu` override it. On an Intel processor it also has KVM honor the guest's caching (honor-guest-pat),
which Venus needs there. The aarch64 script needs QEMU 11.0 or later, whose virt board takes msi=gicv2m, which gives
its PCI devices message interrupts under HVF; the UTM bundle has no PCI devices (tools/utm_bundle.py). Making the
qcow2 images needs qemu-img, which Homebrew's QEMU has and Debian packages as qemu-utils.

Archives hold no owner, permissions beyond 644 and 755, or time but the commit's, and no macOS metadata.

A release, though not a trial, also leaves two things that are not published. Each architecture's SDK is exported
again, so that out/<arch>/sdk names the release and its commit for the ports built against it (library/sdk.md). And
the debug data the build split from every program and library goes to symbols/<arch>.tar.xz beside the release, to
name the frames of a crash a person reports from it: later builds replace those files in the build directories."""

from __future__ import annotations

import argparse
import hashlib
import io
import lzma
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile
from contextlib import suppress

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import buildlock
import hosttools
import releasecheck
import run
import utm_bundle
import version
from layout import ARCHITECTURES, OUT, ROOT, build_directory, target

MODE = "production"

# What each architecture's release is made from, by the name the build gives the mode's file: the PC's stick, and each
# virtual machine's two disks, the system disk a release replaces and the user disk, holding the data volume, that it
# keeps.
STICK = "Desktop.usb"
SEAL = "Desktop.seal"
SYSTEM_DISK = "System.disk"
USER_DISK = "User.disk"
AARCH64_KERNEL = "Kernel.img"
AARCH64_INITRD = "Boot.img"

# The x86_64 virtual machine's disks in its folder; the aarch64 one's are in its UTM bundle (tools/utm_bundle.py).
X86_64_SYSTEM = "System.qcow2"
X86_64_USER = "User.qcow2"

# A virtual machine's user disk, as qemu-img sizes it, all of which its data volume takes at its first boot; and the
# memory the scripts give the machine, in MB.
VM_DISK_SIZE = "64G"
VM_MEMORY = "4096"

# The build's QEMU command for the two-disk machine, the same from every build machine.
COMMAND = "qemu-command-release.txt"

# GitHub refuses a release asset of 2 GB or more.
ASSET_LIMIT = 2 << 30


def git(*arguments: str) -> str:
    return subprocess.run(["git", "-C", ROOT, *arguments], capture_output=True, text=True, check=True).stdout.strip()


def require_clean() -> None:
    # As tools/publish.py marks a build: a submodule at another commit counts, edits inside one do not.
    changed = git("status", "--porcelain", "--untracked-files=no", "--ignore-submodules=dirty")
    if changed:
        raise SystemExit("release: the checkout has uncommitted changes; a release is built from a commit:\n" + changed)


def release_name(trial: bool) -> str:
    """What the release is called: the version the tree names, or for a trial, the commit."""
    if trial:
        return "trial-" + git("rev-parse", "--short=8", "HEAD")
    name = version.read()
    if not version.is_release(name):
        raise SystemExit(
            f"release: version.txt says {name}, which is the tree after a release, not one. Commit the name of a "
            f"release there first (`tools/version.py --today` gives one cut now), or package this commit with --trial."
        )
    tagged = git("tag", "--list", name)
    if tagged and git("rev-list", "-n", "1", name) != git("rev-parse", "HEAD"):
        raise SystemExit(f"release: the tag {name} names another commit, so {name} is already a release.")
    return name


def export_sdk(architecture: str) -> None:
    """Exports the architecture's SDK again, so that its description names this commit: the build exports it only
    when what it holds changes."""
    directory = build_directory(architecture)
    with buildlock.locked(directory):
        with suppress(FileNotFoundError):
            os.remove(os.path.join(directory, "sdk.stamp"))
        subprocess.run(["ninja", "-C", directory, "sdk"], check=True)


def build_command(architecture: str) -> None:
    """Writes the QEMU command the architecture's script is made from, which is not among a mode's media."""
    directory = build_directory(architecture)
    with buildlock.locked(directory):
        subprocess.run(["ninja", "-C", directory, COMMAND], check=True)


def archive_symbols(architecture: str, destination: str, when: int) -> None:
    """An xz-compressed tar of the debug data the build split from every program and library of `architecture`, each
    named as it is in the build directory."""
    directory = build_directory(architecture)
    found = []
    for folder, folders, names in os.walk(directory):
        folders.sort()
        found += [os.path.join(folder, name) for name in sorted(names) if name.endswith(".dbg")]
    with (
        lzma.open(destination, "wb", preset=1) as compressed,
        tarfile.open(fileobj=compressed, mode="w", format=tarfile.PAX_FORMAT) as archive,
    ):
        for path in found:
            with open(path, "rb") as source:
                entry = tar_entry(os.path.relpath(path, directory), os.path.getsize(path), False, when)
                archive.addfile(entry, source)


def shell_word(argument: str, variables: dict[str, str]) -> str:
    """`argument` as a word for sh, with each placeholder in `variables` expanded from the shell variable it names."""
    if not any(placeholder in argument for placeholder in variables):
        return shlex.quote(argument)
    word = re.sub(r'(["\\$`])', r"\\\1", argument)
    for placeholder, variable in variables.items():
        word = word.replace(placeholder, "${" + variable + "}")
    return '"' + word + '"'


def shell_command(command: list[str], variables: dict[str, str]) -> str:
    """`command` as sh lines, an option and its value to a line."""
    lines: list[list[str]] = []
    for argument in command:
        word = shell_word(argument, variables)
        if lines and len(lines[-1]) == 1 and lines[-1][0].startswith("-") and not argument.startswith("-"):
            lines[-1].append(word)
        else:
            lines.append([word])
    return " \\\n  ".join(" ".join(line) for line in lines)


def replace_once(command: list[str], pattern: str, replacement: str) -> list[str]:
    """`command` with the one argument that matches `pattern` rewritten; refuses a command that has none or several,
    so a change to the build's QEMU arguments is noticed here rather than in a broken script."""
    matching = [index for index, argument in enumerate(command) if re.search(pattern, argument)]
    if len(matching) != 1:
        raise SystemExit(f"release: the build's QEMU command has {len(matching)} arguments matching {pattern!r}, not 1")
    result = list(command)
    result[matching[0]] = re.sub(pattern, replacement, command[matching[0]])
    return result


def released_command(path: str) -> list[str]:
    """The build's QEMU command for a machine a person runs: QEMU by name, the display QEMU chooses, and a guest that
    shuts down or restarts as a machine would."""
    with open(path, encoding="utf-8") as source:
        command = source.read().splitlines()
    result = [os.path.basename(command[0])]
    skip = False
    for argument in command[1:]:
        if skip:
            skip = False
        elif argument == "-display":
            skip = True
        elif argument not in ("-no-reboot", "-no-shutdown"):
            result.append(argument)
    return result


# Each script's sound device, with one stream, for playback, so that the host is not asked for its microphone. It names
# no audio backend, so QEMU plays through the first of the host's it can open.
SOUND = {
    "aarch64": ["-device", "virtio-sound-device,streams=1"],
    "x86_64": ["-device", "virtio-sound-pci,streams=1"],
}


def accelerator(native: str, linux: str, host: str, emulated: str) -> str:
    """sh that sets `accel` and `cpu`: the processor `host` where QEMU runs the guest on the host's own, and `emulated`
    otherwise."""
    return (
        f"accel=tcg cpu={shlex.quote(emulated)}\n"
        'case "$(uname -s)-$(uname -m)" in\n'
        f"  {native}) accel=hvf cpu={host} ;;\n"
        f"  Linux-{linux}) if [ -r /dev/kvm ] && [ -w /dev/kvm ]; then accel=kvm cpu={host}; fi ;;\n"
        "esac\n"
    )


def option_value(command: list[str], option: str) -> str:
    """The value the one `option` in `command` is given."""
    if command.count(option) != 1:
        raise SystemExit(f"release: the build's QEMU command does not give {option} once")
    return command[command.index(option) + 1]


def with_memory(command: list[str]) -> list[str]:
    """`command` with the machine's memory VM_MEMORY."""
    option_value(command, "-m")
    result = list(command)
    result[result.index("-m") + 1] = VM_MEMORY
    return result


def aarch64_script(build: str) -> str:
    command = with_memory(released_command(os.path.join(build, COMMAND)))
    emulated = option_value(command, "-cpu")
    command = replace_once(command, r"^(virt,.*)$", r"\1,accel=@ACCEL@@EL2@")
    command[command.index("-cpu") + 1] = "@CPU@"
    command = replace_once(command, r"^Kernel\.img$", f"DesktopOS.utm/Data/{utm_bundle.KERNEL}")
    command = replace_once(command, r"^Boot\.img$", f"DesktopOS.utm/Data/{utm_bundle.INITRD}")
    command = replace_once(command, r"format=raw,(.*)file=System\.disk", r"format=qcow2,\1file=@SYSTEM@")
    command = replace_once(command, r"format=raw,(.*)file=User\.disk", r"format=qcow2,\1file=@USER@")
    command += SOUND["aarch64"]
    return (
        "#!/bin/sh\n"
        "# Boots DesktopOS on QEMU's arm64 virt board, from the files of the UTM virtual machine beside this\n"
        "# script. Needs qemu-system-aarch64 on PATH, of a version whose virt board takes msi=gicv2m (QEMU 11.0\n"
        "# or later). The console is this terminal; the desktop is QEMU's window. Its disks are the virtual\n"
        "# machine's, so the two share one data volume; run one at a time. update.sh moves a later release's\n"
        "# system into an earlier copy, keeping the user disk.\n"
        "#\n"
        "#     ./run.sh [QEMU OPTION ...]     the options are added to QEMU's, such as -display none\n"
        "set -e\n"
        'cd "$(dirname "$0")"\n'
        f"system=DesktopOS.utm/Data/{utm_bundle.SYSTEM_DISK}\n"
        f"user=DesktopOS.utm/Data/{utm_bundle.USER_DISK}\n"
        + accelerator("Darwin-arm64", "aarch64", "host", emulated)
        + "# EL2, which DesktopOS needs to run virtual machines of its own: always there when emulated, and on a Mac\n"
        "# from the M3 with macOS 15. KVM is not asked for it, as few hosts have it.\n"
        "el2=\n"
        'case "$accel" in\n'
        "  tcg) el2=,virtualization=on ;;\n"
        "  hvf)\n"
        "    chip=$(sysctl -n machdep.cpu.brand_string | sed -n 's/^Apple M\\([0-9]*\\).*/\\1/p')\n"
        "    macos=$(sw_vers -productVersion)\n"
        '    if [ "${chip:-0}" -ge 3 ] && [ "${macos%%.*}" -ge 15 ]; then el2=,virtualization=on; fi ;;\n'
        "esac\n"
        "exec "
        + shell_command(
            command,
            {"@ACCEL@": "accel", "@EL2@": "el2", "@CPU@": "cpu", "@SYSTEM@": "system", "@USER@": "user"},
        )
        + ' "$@"\n'
    )


def x86_64_vm_script(build: str) -> str:
    built = with_memory(released_command(os.path.join(build, COMMAND)))
    emulated = option_value(built, "-cpu")
    # The build's display device, which the Venus GPU replaces.
    gpu = next((argument for argument in built if argument.startswith("virtio-gpu-pci")), "")
    venus = gpu.replace("virtio-gpu-pci", "virtio-gpu-gl-pci", 1) + ",hostmem=4G,blob=true,venus=true"
    # The accelerator follows the machine as an option of its own, which takes the accelerator's options as the
    # machine's accel= does not. replace_once refuses a command without exactly one q35 machine.
    replace_once(built, r"^q35(,|$)", r"q35\1")
    machine = next(index for index, argument in enumerate(built) if re.match(r"q35(,|$)", argument))
    command = [*built[: machine + 1], "-accel", "@ACCEL@", *built[machine + 1 :]]
    command[command.index("-cpu") + 1] = "@CPU@"
    command = replace_once(command, r"^(if=pflash,unit=0,.*)file=.*", r"\1file=@CODE@")
    command = replace_once(command, r"file=Uefi-vars\.fd", "file=@VARS@")
    command = replace_once(command, r"format=raw,(.*)file=System\.disk", r"format=qcow2,\1file=@SYSTEM@")
    command = replace_once(command, r"format=raw,(.*)file=User\.disk", r"format=qcow2,\1file=@USER@")
    command = replace_once(command, r"^virtio-gpu-pci\b.*", "@GPU@")
    command += SOUND["x86_64"]
    return (
        "#!/bin/sh\n"
        "# Boots DesktopOS on a PC in QEMU, from System.qcow2 and User.qcow2 beside this script, with virtio\n"
        "# devices and UEFI firmware. Needs qemu-system-x86_64 on PATH and QEMU's edk2 firmware, which this looks\n"
        "# for where QEMU keeps its data, or OVMF_CODE and OVMF_VARS naming the firmware and its variable store's\n"
        "# template. The firmware's variables are kept beside the disks. The console is this terminal; the desktop\n"
        "# is QEMU's window. update.sh moves a later release's system into an earlier copy, keeping User.qcow2.\n"
        "#\n"
        "#     ./run.sh [--gpu | --no-gpu] [QEMU OPTION ...]     the options are added to QEMU's\n"
        "#\n"
        "# The guest is given a GPU that passes Vulkan to the host's through Venus where this finds what that needs:\n"
        "# Linux with a kernel of 6.13 or later, and a QEMU that has virtio-gpu-gl-pci (built with virglrenderer\n"
        "# 1.0 or later) and SDL. Otherwise the guest draws its desktop with the CPU. --gpu gives it the GPU without\n"
        "# looking, and --no-gpu withholds it. The desktop is QEMU's SDL window where QEMU has SDL, which shows the\n"
        "# guest's pixels one to one on a scaled host display, and drawn with OpenGL when the guest has the GPU.\n"
        "#\n"
        "# On an Intel processor KVM maps memory to the guest write-back whatever caching the guest asks for, unless\n"
        "# told to honor the guest's page attributes, and the GPU memory Venus maps write-combined is then not\n"
        "# coherent with the GPU (Mesa's docs/drivers/venus.rst). So with the GPU there this asks for that\n"
        "# (honor-guest-pat), which needs Linux 6.16 and QEMU 11.0 or later, and says so where they are older.\n"
        "set -e\n"
        'cd "$(dirname "$0")"\n'
        f"system={X86_64_SYSTEM}\n"
        f"user={X86_64_USER}\n"
        "gpu=auto\n"
        'case "${1:-}" in\n'
        "  --gpu) gpu=yes; shift ;;\n"
        "  --no-gpu) gpu=no; shift ;;\n"
        "esac\n"
        "# Whether this is Linux of at least version $1.$2.\n"
        "linux_at_least() {\n"
        '  [ "$(uname -s)" = Linux ] || return 1\n'
        "  release=$(uname -r)\n"
        "  major=${release%%.*} minor=${release#*.}\n"
        "  minor=${minor%%[!0-9]*}\n"
        '  [ "$major" -gt "$1" ] || { [ "$major" -eq "$1" ] && [ "${minor:-0}" -ge "$2" ]; }\n'
        "}\n"
        "devices=$(qemu-system-x86_64 -device help 2>/dev/null || true)\n"
        "displays=$(qemu-system-x86_64 -display help 2>/dev/null || true)\n"
        "sdl=no\n"
        "if printf '%s\\n' \"$displays\" | grep -qx sdl; then sdl=yes; fi\n"
        'if [ "$gpu" = auto ]; then\n'
        "  gpu=no\n"
        '  if [ "$(uname -s)" != Linux ]; then\n'
        '    missing="Linux"\n'
        "  elif ! linux_at_least 6 13; then\n"
        '    missing="a Linux kernel of 6.13 or later"\n'
        "  elif ! printf '%s\\n' \"$devices\" | grep -q '\"virtio-gpu-gl-pci\"'; then\n"
        '    missing="a QEMU with virtio-gpu-gl-pci"\n'
        '  elif [ "$sdl" = no ]; then\n'
        '    missing="a QEMU with SDL"\n'
        "  else\n"
        "    gpu=yes\n"
        "  fi\n"
        '  if [ "$gpu" = no ]; then\n'
        '    echo "run.sh: the guest draws with the CPU; a GPU needs $missing (--gpu tries it anyway)." >&2\n'
        "  fi\n"
        "fi\n"
        'if [ "$gpu" = yes ]; then\n'
        f"  device={shlex.quote(venus)}\n"
        '  if [ "$sdl" = yes ]; then set -- -display sdl,gl=on "$@"; else set -- -display gtk,gl=on "$@"; fi\n'
        "else\n"
        f"  device={shlex.quote(gpu)}\n"
        '  if [ "$sdl" = yes ]; then set -- -display sdl "$@"; fi\n'
        "fi\n"
        "code=${OVMF_CODE:-}\n"
        "template=${OVMF_VARS:-}\n"
        'if [ -z "$code" ]; then\n'
        "  # QEMU's own edk2, where QEMU keeps its data, then the OVMF packages of Debian, Fedora and Arch.\n"
        "  for pair in $(qemu-system-x86_64 -L help 2>/dev/null \\\n"
        "        | sed 's|$|/edk2-x86_64-code.fd:edk2-i386-vars.fd|') \\\n"
        "      /usr/share/OVMF/OVMF_CODE_4M.fd:OVMF_VARS_4M.fd /usr/share/edk2/ovmf/OVMF_CODE.fd:OVMF_VARS.fd \\\n"
        "      /usr/share/edk2/x64/OVMF_CODE.4m.fd:OVMF_VARS.4m.fd; do\n"
        '    if [ -f "${pair%%:*}" ]; then\n'
        '      code=${pair%%:*} template=$(dirname "$code")/${pair#*:}\n'
        "      break\n"
        "    fi\n"
        "  done\n"
        "fi\n"
        'if [ -z "$code" ]; then\n'
        '  echo "No UEFI firmware for QEMU was found; name it with OVMF_CODE and OVMF_VARS." >&2\n'
        "  exit 1\n"
        "fi\n"
        "vars=DesktopOS-vars.fd\n"
        '[ -f "$vars" ] || cp "$template" "$vars"\n'
        + accelerator("Darwin-x86_64", "x86_64", "host,x2apic=on", emulated)
        + 'if [ "$accel" = kvm ] && [ "$gpu" = yes ] && grep -q GenuineIntel /proc/cpuinfo 2>/dev/null; then\n'
        + "  version=$(qemu-system-x86_64 --version 2>/dev/null | sed -n '1s/.*version \\([0-9]*\\)\\..*/\\1/p')\n"
        + '  if linux_at_least 6 16 && [ "${version:-0}" -ge 11 ]; then\n'
        + "    accel=kvm,honor-guest-pat=on\n"
        + "  else\n"
        + '    echo "run.sh: on an Intel processor the GPU may read stale memory before Linux 6.16 and QEMU 11.0."'
        + " >&2\n"
        + "  fi\n"
        + "fi\n"
        + "exec "
        + shell_command(
            command,
            {
                "@ACCEL@": "accel",
                "@CPU@": "cpu",
                "@CODE@": "code",
                "@VARS@": "vars",
                "@SYSTEM@": "system",
                "@USER@": "user",
                "@GPU@": "device",
            },
        )
        + ' "$@"\n'
    )


# sh that replaces each of the files named in $names in the folder $to with this release's from $from, writing each
# beside its old one first and renaming it into place, so that a copy cut short leaves the old file whole.
REPLACE_FILES = 'for name in $names; do\n  cp "$from/$name" "$to/.$name.new"\n  mv "$to/.$name.new" "$to/$name"\ndone\n'


def x86_64_update_script() -> str:
    return (
        "#!/bin/sh\n"
        "# Updates an earlier copy of this virtual machine to this release: copies this release's system disk,\n"
        f"# {X86_64_SYSTEM}, run.sh and this script into OLD, the earlier copy's folder, keeping its user disk,\n"
        f"# {X86_64_USER}, which holds /User, and its firmware's variables. Stop the machine first.\n"
        "#\n"
        "#     ./update.sh OLD\n"
        "set -e\n"
        'if [ $# -ne 1 ]; then echo "usage: $0 OLD, the folder of the copy to update" >&2; exit 2; fi\n'
        'here=$(cd "$(dirname "$0")" && pwd)\n'
        'old=$(cd "$1" && pwd)\n'
        f'if [ ! -f "$old/{X86_64_USER}" ]; then\n'
        f'  echo "update.sh: $old has no {X86_64_USER}, which a release keeping /User on a disk of its own has." >&2\n'
        "  exit 1\n"
        "fi\n"
        'if [ "$old" = "$here" ]; then echo "update.sh: $old is this release\'s own folder." >&2; exit 1; fi\n'
        f'from=$here to=$old names="{X86_64_SYSTEM} run.sh update.sh"\n'
        + REPLACE_FILES
        + f'echo "Updated $old, whose {X86_64_USER} is as it was. Start it with $old/run.sh."\n'
    )


def aarch64_update_script() -> str:
    data = "DesktopOS.utm/Data"
    return (
        "#!/bin/sh\n"
        "# Updates an earlier copy of this virtual machine to this release: copies this release's kernel, boot\n"
        f"# archive, system disk ({utm_bundle.SYSTEM_DISK}) and configuration into its UTM bundle, keeping its user\n"
        f"# disk, {utm_bundle.USER_DISK}, which holds /User. Of its configuration it keeps its name, identity and\n"
        "# icon in UTM, and its memory and processors. OLD is the earlier copy's folder, whose run.sh and\n"
        "# update.sh are replaced too, or its DesktopOS.utm, wherever UTM keeps it (Show in Finder, in the\n"
        "# machine's menu in UTM). Stop the machine first. Keeping the configuration needs plutil, which macOS\n"
        "# has; elsewhere this release's replaces it whole.\n"
        "#\n"
        "#     ./update.sh OLD\n"
        "set -e\n"
        "if [ $# -ne 1 ]; then\n"
        '  echo "usage: $0 OLD, the folder or DesktopOS.utm of the copy to update" >&2\n'
        "  exit 2\n"
        "fi\n"
        'here=$(cd "$(dirname "$0")" && pwd)\n'
        'case "${1%/}" in\n'
        '  *.utm) bundle=$(cd "$1" && pwd) folder= ;;\n'
        '  *) folder=$(cd "$1" && pwd); bundle=$folder/DesktopOS.utm ;;\n'
        "esac\n"
        f'if [ ! -f "$bundle/Data/{utm_bundle.USER_DISK}" ]; then\n'
        f'  echo "update.sh: $bundle has no Data/{utm_bundle.USER_DISK}, which a release keeping /User on a disk'
        ' of its own has." >&2\n'
        "  exit 1\n"
        "fi\n"
        'if [ "$bundle" = "$here/DesktopOS.utm" ]; then\n'
        '  echo "update.sh: $1 is this release\'s own." >&2\n'
        "  exit 1\n"
        "fi\n"
        'config="$bundle/.config.plist.new"\n'
        'cp "$here/DesktopOS.utm/config.plist" "$config"\n'
        "if command -v plutil >/dev/null 2>&1; then\n"
        '  information=$(plutil -extract Information xml1 -o - "$bundle/config.plist")\n'
        '  plutil -replace Information -xml "$information" "$config"\n'
        "  for key in System.MemorySize System.CPUCount; do\n"
        '    if value=$(plutil -extract "$key" raw -o - "$bundle/config.plist" 2>/dev/null); then\n'
        '      plutil -replace "$key" -integer "$value" "$config"\n'
        "    fi\n"
        "  done\n"
        "fi\n"
        f'from=$here/{data} to=$bundle/Data names="{utm_bundle.KERNEL} {utm_bundle.INITRD} {utm_bundle.SYSTEM_DISK}"\n'
        + REPLACE_FILES
        + 'mv "$config" "$bundle/config.plist"\n'
        'if [ -n "$folder" ]; then\n'
        '  from=$here to=$folder names="run.sh update.sh"\n'
        + "".join("  " + line + "\n" for line in REPLACE_FILES.splitlines())
        + "fi\n"
        + f'echo "Updated $bundle, whose {utm_bundle.USER_DISK} is as it was."\n'
    )


def qemu_img(build: str) -> str:
    """qemu-img beside the QEMU the build found, or else on PATH."""
    with open(os.path.join(build, COMMAND), encoding="utf-8") as source:
        beside = os.path.join(os.path.dirname(source.readline().strip()), "qemu-img")
    found = beside if os.access(beside, os.X_OK) else shutil.which("qemu-img")
    if not found:
        raise SystemExit(
            "release: qemu-img is needed to make the virtual machines' disks:  "
            + hosttools.install("qemu", "qemu-utils")
        )
    return found


def make_qcow2(tool: str, source: str, destination: str, size: str | None = None) -> None:
    """`source`, a raw disk, as a qcow2 image, which holds only the clusters the disk uses, of `size` if given and
    otherwise of the disk's own."""
    subprocess.run([tool, "convert", "-q", "-f", "raw", "-O", "qcow2", source, destination], check=True)
    if size:
        subprocess.run([tool, "resize", "-q", "-f", "qcow2", destination, size], check=True)


def compress(source: str, destination: str) -> None:
    with open(source, "rb") as reader, lzma.open(destination, "wb", preset=6) as writer:
        shutil.copyfileobj(reader, writer, 16 << 20)


def tar_entry(name: str, size: int, executable: bool, when: int) -> tarfile.TarInfo:
    entry = tarfile.TarInfo(name)
    entry.size = size
    entry.mode = 0o755 if executable else 0o644
    entry.mtime = when
    entry.uid = entry.gid = 0
    entry.uname = entry.gname = ""
    return entry


def package_tar(
    destination: str, folder: str, files: list[tuple[str, str]], scripts: dict[str, str], when: int
) -> None:
    """An xz-compressed tar of `files`, (name, path) pairs, and `scripts`, by name, in a folder named `folder`."""
    with (
        lzma.open(destination, "wb", preset=6) as compressed,
        tarfile.open(fileobj=compressed, mode="w", format=tarfile.PAX_FORMAT) as archive,
    ):
        for name, script in scripts.items():
            data = script.encode()
            archive.addfile(tar_entry(f"{folder}/{name}", len(data), True, when), io.BytesIO(data))
        for name, path in files:
            with open(path, "rb") as source:
                archive.addfile(tar_entry(f"{folder}/{name}", os.path.getsize(path), False, when), source)


def zip_entry(name: str, executable: bool, when: int) -> zipfile.ZipInfo:
    # A zip's own times are local and from 1980. The commit's, read as UTC, says no more about where it was made; the
    # extended timestamp field, which unzip reads in its place but the Finder does not, gives the time itself.
    entry = zipfile.ZipInfo(name, time.gmtime(max(when, 315532800))[:6])
    entry.extra = struct.pack("<HHBl", 0x5455, 5, 1, when)
    entry.create_system = 3
    mode = 0o40755 if name.endswith("/") else (0o100755 if executable else 0o100644)
    entry.external_attr = mode << 16
    entry.compress_type = zipfile.ZIP_STORED if name.endswith("/") else zipfile.ZIP_DEFLATED
    return entry


def package_zip(
    destination: str, folder: str, entries: list[tuple[str, str | bytes]], scripts: dict[str, str], when: int
) -> None:
    """A zip of `entries`, (name, path or contents) pairs, and `scripts`, by name, in a folder named `folder`, with an
    entry for each directory, as the Finder's Archive Utility makes them."""
    with zipfile.ZipFile(destination, "w", compresslevel=9) as archive:
        directories = sorted({f"{folder}/{os.path.dirname(name)}/".replace("//", "/") for name, _ in entries})
        for directory in [f"{folder}/", *(each for each in directories if each != f"{folder}/")]:
            archive.writestr(zip_entry(directory, False, when), b"")
        for name, script in scripts.items():
            archive.writestr(zip_entry(f"{folder}/{name}", True, when), script.encode())
        for name, content in entries:
            entry = zip_entry(f"{folder}/{name}", False, when)
            if isinstance(content, bytes):
                archive.writestr(entry, content)
                continue
            with open(content, "rb") as source, archive.open(entry, "w", force_zip64=True) as writer:
                shutil.copyfileobj(source, writer, 16 << 20)


def sha256(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as source:
        while chunk := source.read(16 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--trial", action="store_true", help="package any commit, named by its hash")
    parser.add_argument("--no-build", action="store_true", help="package what the build directories hold already")
    options = parser.parse_args()

    require_clean()
    name = release_name(options.trial)
    when = int(git("log", "-1", "--format=%ct", "HEAD"))

    if not options.no_build:
        run.prepare(MODE, "x86_64", STICK)
        for architecture in ("x86_64", "aarch64"):
            run.prepare(MODE, architecture, SYSTEM_DISK)
            build_command(architecture)
        if not options.trial:
            for architecture in ARCHITECTURES:
                export_sdk(architecture)
    # The build reads only tracked files, but one that changed while it ran would not be the commit's.
    require_clean()

    x86_64 = build_directory("x86_64")
    aarch64 = build_directory("aarch64")
    stick = os.path.join(x86_64, target(MODE, STICK))
    x86_64_system, x86_64_user = (os.path.join(x86_64, target(MODE, each)) for each in (SYSTEM_DISK, USER_DISK))
    kernel, initrd, aarch64_system, aarch64_user = (
        os.path.join(aarch64, target(MODE, each)) for each in (AARCH64_KERNEL, AARCH64_INITRD, SYSTEM_DISK, USER_DISK)
    )
    media = [stick, x86_64_system, x86_64_user, kernel, initrd, aarch64_system, aarch64_user]
    missing = [path for path in media if not os.path.exists(path)]
    if missing:
        raise SystemExit("release: the build has not made " + ", ".join(os.path.relpath(p, ROOT) for p in missing))

    machine = f"DesktopOS {name}"
    configuration = utm_bundle.plist(machine)
    scripts = {
        "x86_64-vm": {"run.sh": x86_64_vm_script(x86_64), "update.sh": x86_64_update_script()},
        "aarch64": {"run.sh": aarch64_script(aarch64), "update.sh": aarch64_update_script()},
    }
    print("Checking the media for anything that names this machine.", flush=True)
    checks = releasecheck.rules()
    found = releasecheck.check(media, checks)
    texts = [(f"{package}/{each}", text) for package, files in scripts.items() for each, text in files.items()]
    for label, text in [*texts, ("DesktopOS.utm/config.plist", configuration.decode())]:
        releasecheck.scan(text.encode(), label, found, checks)
    if found:
        print("release: refused; these would be published:", file=sys.stderr)
        for line in found:
            print("  " + line, file=sys.stderr)
        return 1

    output = os.path.join(OUT, "release", name)
    shutil.rmtree(output, ignore_errors=True)
    os.makedirs(output)
    image = f"DesktopOS-{name}-x86_64.img"
    vm = f"DesktopOS-{name}-x86_64-vm"
    utm = f"DesktopOS-{name}-aarch64"
    assets = [image + ".xz", vm + ".tar.xz", utm + ".zip"]

    print(f"Compressing {image}.", flush=True)
    compress(stick, os.path.join(output, assets[0]))

    tool = qemu_img(x86_64)
    with tempfile.TemporaryDirectory(dir=output) as scratch:
        print(f"Packaging {assets[1]}.", flush=True)
        disks = []
        for source, disk, size in ((x86_64_system, X86_64_SYSTEM, None), (x86_64_user, X86_64_USER, VM_DISK_SIZE)):
            make_qcow2(tool, source, os.path.join(scratch, "x86_64-" + disk), size)
            disks.append((disk, os.path.join(scratch, "x86_64-" + disk)))
        package_tar(os.path.join(output, assets[1]), vm, disks, scripts["x86_64-vm"], when)

        print(f"Packaging {assets[2]}.", flush=True)
        bundle: list[tuple[str, str | bytes]] = [
            ("DesktopOS.utm/config.plist", configuration),
            (f"DesktopOS.utm/Data/{utm_bundle.KERNEL}", kernel),
            (f"DesktopOS.utm/Data/{utm_bundle.INITRD}", initrd),
        ]
        for source, disk, size in (
            (aarch64_system, utm_bundle.SYSTEM_DISK, None),
            (aarch64_user, utm_bundle.USER_DISK, VM_DISK_SIZE),
        ):
            make_qcow2(tool, source, os.path.join(scratch, "aarch64-" + disk), size)
            bundle.append((f"DesktopOS.utm/Data/{disk}", os.path.join(scratch, "aarch64-" + disk)))
        package_zip(os.path.join(output, assets[2]), utm, bundle, scripts["aarch64"], when)

    for asset in assets:
        if os.path.getsize(os.path.join(output, asset)) >= ASSET_LIMIT:
            raise SystemExit(f"release: {asset} is 2 GB or more, which GitHub refuses as a release asset")
    with open(os.path.join(output, "SHA256SUMS"), "w", encoding="utf-8") as sums:
        for asset in assets:
            sums.write(f"{sha256(os.path.join(output, asset))}  {asset}\n")
    assets.append("SHA256SUMS")

    print(f"\nThe release is in {os.path.relpath(output, ROOT)}:")
    for asset in assets:
        print(f"  {asset}  {os.path.getsize(os.path.join(output, asset)) / (1 << 20):.1f} MB")
    print(f"\nIt was built from commit {git('rev-parse', 'HEAD')}, and its system volumes are sealed:")
    for architecture in ARCHITECTURES:
        with open(os.path.join(build_directory(architecture), target(MODE, SEAL)), encoding="ascii") as seal:
            print(f"  {architecture}  {seal.read().strip()}")
    if options.trial:
        print("\nA trial is not published.")
        return 0

    symbols = os.path.join(output, "symbols")
    os.makedirs(symbols)
    for architecture in ARCHITECTURES:
        print(f"Keeping the debug data of {architecture}.", flush=True)
        archive_symbols(architecture, os.path.join(symbols, architecture + ".tar.xz"), when)

    # The notes are a person's, kept beside the release's directory, which packaging it again starts over.
    notes = os.path.relpath(output, ROOT) + ".md"
    paths = " ".join(shlex.quote(os.path.relpath(os.path.join(output, asset), ROOT)) for asset in assets)
    tag, title = shlex.quote(name), shlex.quote("DesktopOS " + name)
    print(
        f"\nNothing was published, and symbols/ never is. Once these files have been tried, and {notes} holds the\n"
        "release's notes, tag the commit and make a draft of the release, which only you see:\n\n"
        f"  git tag -a {tag} -m {title}\n"
        f"  git push origin {tag}\n"
        f"  gh release create {tag} --verify-tag --draft --title {title} --notes-file {shlex.quote(notes)} {paths}\n\n"
        "A published release's files and tag can never change, and nothing can be added to it, so read the draft\n"
        "and try a download from it first. Then publish it:\n\n"
        f"  gh release edit {tag} --draft=false --latest"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
