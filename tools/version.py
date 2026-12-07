#!/usr/bin/env python3
"""The version of DesktopOS this tree is: the one line of version.txt, which the build compiles into the system
(building.md#releases).

    tools/version.py              the tree's version
    tools/version.py --today      what a release cut now would be named

A release is named by the UTC date it was cut, 2026.12.07, and a later one cut the same day by a count after it,
2026.12.07.1. Text sorts the names in the order of the releases. The commit a release is made from holds its name;
the commit after it adds +dev, which every build keeps until the next release: 2026.12.07+dev is the tree after that
release, and 0+dev the tree before the first."""

from __future__ import annotations

import argparse
import datetime
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FILE = os.path.join(ROOT, "version.txt")

DEVELOPMENT = "+dev"
RELEASE = re.compile(r"(\d{4})\.(\d{2})\.(\d{2})(?:\.([1-9]\d*))?")


def is_release(version: str) -> bool:
    """Whether `version` names a release: a date that exists, and perhaps a count."""
    match = RELEASE.fullmatch(version)
    if not match:
        return False
    try:
        datetime.date(int(match[1]), int(match[2]), int(match[3]))
    except ValueError:
        return False
    return True


def read() -> str:
    """The tree's version, refused unless it is a release's name, one with +dev after it, or 0+dev."""
    with open(FILE, encoding="ascii") as source:
        version = source.read().strip()
    base = version.removesuffix(DEVELOPMENT)
    if not (is_release(base) or (base == "0" and version != base)):
        raise SystemExit(f"version.txt holds {version!r}, which names no release; see tools/version.py.")
    return version


def today(taken: set[str]) -> str:
    """The name of a release cut now, given the names `taken` already."""
    date = datetime.datetime.now(datetime.timezone.utc).strftime("%Y.%m.%d")
    if date not in taken:
        return date
    count = 1
    while f"{date}.{count}" in taken:
        count += 1
    return f"{date}.{count}"


def tags() -> set[str]:
    """The releases tagged in this clone."""
    listed = subprocess.run(["git", "-C", ROOT, "tag", "--list"], capture_output=True, text=True, check=True)
    return {tag for tag in listed.stdout.split() if is_release(tag)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--today", action="store_true", help="what a release cut now would be named")
    options = parser.parse_args()
    print(today(tags()) if options.today else read())
    return 0


if __name__ == "__main__":
    sys.exit(main())
