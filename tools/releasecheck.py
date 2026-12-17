#!/usr/bin/env python3
"""Refuse release media that would publish a secret, a string on the private deny list, or something that names the
machine that built them.

    tools/releasecheck.py FILE_OR_DIRECTORY ...

Each file is read whole, as bytes. A disk is read as its GPT lists it and a desktopfs volume, alone or at the offset
mkdesktopfs gives one, as the system reads it: every file and name in the volume's live tree, decompressed. Anything
else, such as the kernel, the boot archive or the EFI system partition, whose FAT keeps files as they are, is read as
it is. A directory is read file by file.

The rules are tools/pushcheck.py's, its built-in ones and the deny list, with a private key's header counted only
when its body follows it, and these, from the machine running the check: the repository's directory and its ports
checkout's, the home directory, the user's name as a home directory names it, the host's names, git's user.email,
Homebrew's prefix and macOS's per-user temporary directories. A host's name that is an ordinary word, such as "server",
counts only after the user's name and an @. A finding names its rule and where it is, never the text it matched, and
the check fails. building.md#file-names describes how the build keeps such names out; a finding is a place it does
not."""

from __future__ import annotations

import getpass
import os
import re
import shutil
import socket
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gpt
import pushcheck
from layout import ROOT
from mkdesktopfs import DEFAULT_PARTITION_OFFSET, MAGIC, OBJECT_ROOT, TYPE_DIRECTORY, Volume

SUPERBLOCK_SIZE = 4096


def literal(text: str) -> re.Pattern[bytes]:
    return re.compile(re.escape(text.encode()), re.IGNORECASE)


# Host names that are ordinary words, found throughout the system whatever machine built it.
ORDINARY_NAMES = {"builder", "debian", "desktop", "laptop", "localhost", "server", "ubuntu", "workstation"}


def host_names() -> list[str]:
    names = {socket.gethostname()}
    if shutil.which("scutil"):
        for key in ("ComputerName", "LocalHostName", "HostName"):
            result = subprocess.run(["scutil", "--get", key], capture_output=True, text=True, check=False)
            if result.returncode == 0:
                names.add(result.stdout.strip())
    return sorted(names | {name.split(".")[0] for name in names})


def is_ordinary(name: str) -> bool:
    """Whether a host's name would match ordinary text, as one as short as "mac" does."""
    return len(name) < 6 or name.lower() in ORDINARY_NAMES


def host_rules() -> list[tuple[str, re.Pattern[bytes]]]:
    rules = []
    for directory in sorted({ROOT, os.path.realpath(ROOT)}):
        rules.append(("the repository's directory", literal(directory)))
        rules.append(("the ports checkout's directory", literal(directory + "-Ports")))
    home = os.path.expanduser("~")
    rules.append(("the home directory", literal(home)))
    user = getpass.getuser()
    rules.append(("the user's name in a home directory", re.compile(rb"/(?:Users|home)/" + re.escape(user.encode()))))
    names = host_names()
    rules += [("the host's name", literal(name)) for name in names if not is_ordinary(name)]
    rules += [("the user's name at the host's", literal(f"{user}@{name}")) for name in names if name]
    email = subprocess.run(["git", "-C", ROOT, "config", "user.email"], capture_output=True, text=True, check=False)
    if email.stdout.strip():
        rules.append(("git's user.email", literal(email.stdout.strip())))
    rules.append(("Homebrew's prefix", re.compile(rb"/opt/homebrew/")))
    rules.append(("a macOS per-user temporary directory", re.compile(rb"/var/folders/[0-9a-z_]{2}/")))
    return rules


# A program that reads or writes keys, such as ssh-keygen, holds the header as a string of its own;
# a key has its base64 body on the lines after it, after the fields an encrypted PEM key has.
PRIVATE_KEY = re.compile(
    rb"-----BEGIN (?:[A-Z0-9]+ )*PRIVATE KEY(?: BLOCK)?-----\r?\n"
    rb"(?:[A-Za-z-]+: [^\r\n]*\r?\n)*(?:\r?\n)?[A-Za-z0-9+/=\r\n]{64}"
)


def rules() -> list[tuple[str, re.Pattern[bytes]]]:
    pushed = [(name, PRIVATE_KEY if name == "a private key" else pattern) for name, pattern in pushcheck.load_rules()]
    return pushed + host_rules()


def scan(data: bytes, where: str, found: list[str], checks: list[tuple[str, re.Pattern[bytes]]]) -> None:
    for name, pattern in checks:
        match = pattern.search(data)
        if match:
            found.append(f"{where}: {name}, at byte {match.start()}")


def volume_at(data: bytes) -> int | None:
    """Where a desktopfs volume starts in `data`, if one does."""
    for offset in (0, DEFAULT_PARTITION_OFFSET):
        if data[offset : offset + len(MAGIC)] == MAGIC:
            return offset
    return None


def check_volume(data: bytes, where: str, found: list[str], checks: list[tuple[str, re.Pattern[bytes]]]) -> None:
    volume = Volume(data)
    scan(volume.label.encode() if volume.label else b"", where + " (its label)", found, checks)

    def descend(number: int, path: str) -> None:
        for name, obj, kind, _ in volume.entries(number):
            child = path + "/" + name
            scan(name.encode(), f"{where}:{child} (its name)", found, checks)
            if kind == TYPE_DIRECTORY:
                descend(obj, child)
            else:
                scan(volume.read(volume.header(obj)), f"{where}:{child}", found, checks)

    descend(OBJECT_ROOT, "")


def check_file(path: str, found: list[str], checks: list[tuple[str, re.Pattern[bytes]]]) -> None:
    with open(path, "rb") as file:
        data = file.read()
    # Whole, for what is outside any volume, and for a volume's blocks as they are stored.
    scan(data, path, found, checks)

    partitions = gpt.read_partitions(data[: (gpt.GPT_RESERVED_SECTORS + 1) * gpt.SECTOR_SIZE])
    if partitions:
        for name, first, length in partitions:
            part = data[first : first + length]
            if part[: len(MAGIC)] == MAGIC:
                check_volume(part, f"{path} (partition {name})", found, checks)
        return

    offset = volume_at(data)
    if offset is not None:
        check_volume(data[offset:], path, found, checks)


def check(paths: list[str], checks: list[tuple[str, re.Pattern[bytes]]] | None = None) -> list[str]:
    checks = rules() if checks is None else checks
    found: list[str] = []
    for path in paths:
        if os.path.isdir(path):
            for parent, _, names in sorted(os.walk(path)):
                for name in sorted(names):
                    check_file(os.path.join(parent, name), found, checks)
        else:
            check_file(path, found, checks)
    return found


def main(arguments: list[str]) -> int:
    if not arguments or arguments[0] in ("-h", "--help"):
        print(__doc__)
        return 0 if arguments else 2
    found = check(arguments)
    if not found:
        print("release check: nothing found")
        return 0
    print("release check: these would be published:", file=sys.stderr)
    for line in found:
        print("  " + line, file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
