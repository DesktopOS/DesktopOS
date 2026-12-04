#!/usr/bin/env python3
"""Build and package a release of DesktopOS from a clean checkout at a tag. It publishes nothing: it ends by printing
the commands that would.

    tools/release.py              the tag at HEAD, into out/release/<tag>
    tools/release.py --trial      HEAD without a tag, named by its commit, for trying the packaging; never published

Both architectures' production media are built, as tools/run.py builds them, and taken from the build directories
rather than out/, where runs change the data volume. They are checked with tools/releasecheck.py before anything is
packaged, and the release is refused if it finds anything. The release is:

    DesktopOS-<name>-x86_64.img.xz     the PC's boot stick, Desktop.usb: written to a USB stick, it boots a PC through
                                       its UEFI firmware, with Secure Boot off; run-x86_64.sh boots it in QEMU
    run-x86_64.sh                      that QEMU command, which looks for QEMU's UEFI firmware where it is installed
    DesktopOS-<name>-aarch64.tar.xz    the virt board's kernel, boot archive and volumes, and run.sh, which boots them
                                       in QEMU
    SHA256SUMS

The QEMU commands are the build's own, without the display and stop-at-exit options tools/run.py uses, and with an
accelerator chosen where the script runs: HVF on a Mac, KVM on Linux where /dev/kvm is open, and otherwise TCG.
run-x86_64.sh takes the firmware QEMU installs with itself, as Homebrew's QEMU does, or else a Linux distribution's
OVMF package at its usual path; only Homebrew's has been tried.
Archives hold no owner, permissions beyond 644 and 755, or time but the commit's, and no macOS metadata."""

from __future__ import annotations

import argparse
import hashlib
import io
import lzma
import os
import re
import shlex
import shutil
import subprocess
import sys
import tarfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import releasecheck
import run
from layout import OUT, ROOT, build_directory, target

MODE = "production"

# What each architecture's release holds, by the name the build gives the mode's file and the name it is released as.
X86_64_IMAGE = "Desktop.usb"
AARCH64_FILES = ["Kernel.img", "Boot.img", "Boot.disk", "Desktop.img", "Data.img"]

# GitHub refuses a release asset of 2 GiB or more.
ASSET_LIMIT = 2 << 30


def git(*arguments: str) -> str:
    return subprocess.run(["git", "-C", ROOT, *arguments], capture_output=True, text=True, check=True).stdout.strip()


def require_clean() -> None:
    # As tools/publish.py marks a build: a submodule at another commit counts, edits inside one do not.
    changed = git("status", "--porcelain", "--untracked-files=no", "--ignore-submodules=dirty")
    if changed:
        raise SystemExit("release: the checkout has uncommitted changes; a release is built from a commit:\n" + changed)


def release_name(trial: bool) -> str:
    tags = git("tag", "--points-at", "HEAD").split()
    if trial:
        return "trial-" + git("rev-parse", "--short=8", "HEAD")
    if len(tags) != 1:
        raise SystemExit(
            "release: HEAD has no tag; tag the commit to release (git tag v0.1.0), or package it with --trial."
            if not tags
            else f"release: HEAD has more than one tag ({', '.join(tags)}); a release is named by one."
        )
    return tags[0]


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


def accelerator(native: str, linux: str, choose_cpu: bool) -> str:
    """sh that sets `accel`, and with `choose_cpu`, `cpu`: the host's processor where QEMU runs on it natively and
    the most QEMU emulates otherwise."""

    def set_to(accel: str, cpu: str) -> str:
        return f"accel={accel}" + (f" cpu={cpu}" if choose_cpu else "")

    return (
        'case "$(uname -s)-$(uname -m)" in\n'
        f"  {native}) {set_to('hvf', 'host')} ;;\n"
        f"  Linux-{linux}) if [ -r /dev/kvm ] && [ -w /dev/kvm ]; then {set_to('kvm', 'host')};"
        f" else {set_to('tcg', 'max')}; fi ;;\n"
        f"  *) {set_to('tcg', 'max')} ;;\n"
        "esac\n"
    )


def aarch64_script(build: str) -> str:
    command = released_command(os.path.join(build, "qemu-command.txt"))
    command = replace_once(command, r"\baccel=\w+", "accel=@ACCEL@")
    command = replace_once(command, r"^host$", "@CPU@")
    return (
        "#!/bin/sh\n"
        "# Boots DesktopOS on QEMU's arm64 virt board, from the files beside this script. Needs qemu-system-aarch64\n"
        "# on PATH. The console is this terminal; the desktop is QEMU's window.\n"
        "#\n"
        "#     ./run.sh [QEMU OPTION ...]     the options are added to QEMU's, such as -display none\n"
        "set -e\n"
        'cd "$(dirname "$0")"\n'
        + accelerator("Darwin-arm64", "aarch64", choose_cpu=True)
        + "exec "
        + shell_command(command, {"@ACCEL@": "accel", "@CPU@": "cpu"})
        + ' "$@"\n'
    )


def x86_64_script(build: str, image: str) -> str:
    command = released_command(os.path.join(build, "qemu-command-usb.txt"))
    command = replace_once(command, r"^q35$", "q35,accel=@ACCEL@")
    command = replace_once(command, r"file=[^,]*edk2-x86_64-code\.fd", "file=@CODE@")
    command = replace_once(command, r"file=Uefi-vars\.fd", "file=@VARS@")
    command = replace_once(command, r"filename=Desktop\.usb", "filename=@IMAGE@")
    return (
        "#!/bin/sh\n"
        "# Boots DesktopOS's PC boot stick in QEMU, as a USB stick on a PC with UEFI firmware. Needs\n"
        "# qemu-system-x86_64 on PATH and QEMU's edk2 firmware, which this looks for where QEMU keeps its data,\n"
        "# or OVMF_CODE and OVMF_VARS naming the firmware and its variable store's template. The firmware's\n"
        "# variables are kept beside the image. The console is this terminal; the desktop is QEMU's window.\n"
        "#\n"
        f"#     ./run-x86_64.sh [IMAGE] [QEMU OPTION ...]     IMAGE is {image} beside this script unless\n"
        "#                                                   named; the options are added to QEMU's\n"
        "set -e\n"
        f'image="$(dirname "$0")/{image}"\n'
        'case "${1:-}" in\n'
        "  ''|-*) ;;\n"
        "  *) image=$1; shift ;;\n"
        "esac\n"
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
        "vars=${image%.img}-vars.fd\n"
        '[ -f "$vars" ] || cp "$template" "$vars"\n'
        # The build's processor model, which every accelerator offers.
        + accelerator("Darwin-x86_64", "x86_64", choose_cpu=False)
        + "exec "
        + shell_command(command, {"@ACCEL@": "accel", "@CODE@": "code", "@VARS@": "vars", "@IMAGE@": "image"})
        + ' "$@"\n'
    )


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


def package_tar(destination: str, folder: str, files: list[tuple[str, str]], script: str, when: int) -> None:
    """An xz-compressed tar of `files`, (name, path) pairs, and run.sh, in a folder named `folder`."""
    with (
        lzma.open(destination, "wb", preset=6) as compressed,
        tarfile.open(fileobj=compressed, mode="w", format=tarfile.PAX_FORMAT) as archive,
    ):
        data = script.encode()
        archive.addfile(tar_entry(f"{folder}/run.sh", len(data), True, when), io.BytesIO(data))
        for name, path in files:
            with open(path, "rb") as source:
                archive.addfile(tar_entry(f"{folder}/{name}", os.path.getsize(path), False, when), source)


def sha256(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as source:
        while chunk := source.read(16 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--trial", action="store_true", help="package HEAD without a tag, named by its commit")
    parser.add_argument("--no-build", action="store_true", help="package what the build directories hold already")
    options = parser.parse_args()

    require_clean()
    name = release_name(options.trial)
    when = int(git("log", "-1", "--format=%ct", "HEAD"))

    if not options.no_build:
        run.prepare(MODE, "x86_64", X86_64_IMAGE)
        run.prepare(MODE, "aarch64")
    # The build reads only tracked files, but one that changed while it ran would not be the commit's.
    require_clean()

    x86_64 = build_directory("x86_64")
    aarch64 = build_directory("aarch64")
    usb = os.path.join(x86_64, target(MODE, X86_64_IMAGE))
    files = [(each, os.path.join(aarch64, target(MODE, each))) for each in AARCH64_FILES]
    missing = [path for path in [usb, *(path for _, path in files)] if not os.path.exists(path)]
    if missing:
        raise SystemExit("release: the build has not made " + ", ".join(os.path.relpath(p, ROOT) for p in missing))

    image = f"DesktopOS-{name}-x86_64.img"
    scripts = {"run-x86_64.sh": x86_64_script(x86_64, image), "run.sh": aarch64_script(aarch64)}
    print("Checking the media for anything that names this machine.", flush=True)
    checks = releasecheck.rules()
    found = releasecheck.check([usb, *(path for _, path in files)], checks)
    for label, text in scripts.items():
        releasecheck.scan(text.encode(), label, found, checks)
    if found:
        print("release: refused; these would be published:", file=sys.stderr)
        for line in found:
            print("  " + line, file=sys.stderr)
        return 1

    output = os.path.join(OUT, "release", name)
    shutil.rmtree(output, ignore_errors=True)
    os.makedirs(output)
    assets = [image + ".xz", "run-x86_64.sh", f"DesktopOS-{name}-aarch64.tar.xz"]

    print(f"Compressing {image}.", flush=True)
    compress(usb, os.path.join(output, assets[0]))
    script = os.path.join(output, assets[1])
    with open(script, "w", encoding="utf-8") as writer:
        writer.write(scripts["run-x86_64.sh"])
    os.chmod(script, 0o755)
    print(f"Packaging {assets[2]}.", flush=True)
    package_tar(os.path.join(output, assets[2]), f"DesktopOS-{name}-aarch64", files, scripts["run.sh"], when)

    for asset in assets:
        if os.path.getsize(os.path.join(output, asset)) >= ASSET_LIMIT:
            raise SystemExit(f"release: {asset} is 2 GiB or more, which GitHub refuses as a release asset")
    with open(os.path.join(output, "SHA256SUMS"), "w", encoding="utf-8") as sums:
        for asset in assets:
            sums.write(f"{sha256(os.path.join(output, asset))}  {asset}\n")
    assets.append("SHA256SUMS")

    print(f"\nThe release is in {os.path.relpath(output, ROOT)}:")
    for asset in assets:
        print(f"  {asset}  {os.path.getsize(os.path.join(output, asset)) / (1 << 20):.1f} MiB")
    if options.trial:
        print("\nA trial is not published.")
        return 0
    paths = " ".join(shlex.quote(os.path.relpath(os.path.join(output, asset), ROOT)) for asset in assets)
    print(
        "\nNothing was published. To publish it as a draft to review on GitHub:\n\n"
        f"  git push origin {shlex.quote(name)}\n"
        f"  gh release create {shlex.quote(name)} --verify-tag --draft --title {shlex.quote('DesktopOS ' + name)}"
        f" --generate-notes {paths}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
