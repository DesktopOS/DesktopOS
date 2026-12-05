#!/usr/bin/env python3
"""Populates the submodules under external/ that the build reads, each at depth one, without its history.

Every top-level submodule is fetched, and of the submodules those have in turn only the ones the build reads: the
Boost libraries external/meson.build lists in `boost_libs`, and jq's Oniguruma. `git submodule update --recursive`
would fetch the rest too, all of Boost's 170 libraries and OpenSSL's test suites among them. Run it again after a
pull that moves a submodule or adds one; it fetches only what changed."""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The submodules of submodules the build reads, by the submodule that has them. Boost's are read from
# external/meson.build, which is what includes them.
NESTED = {"external/jq": ["vendor/oniguruma"]}


def boost_libraries() -> list[str]:
    """The Boost libraries external/meson.build puts on the include path."""
    with open(os.path.join(ROOT, "external", "meson.build"), encoding="utf-8") as handle:
        text = handle.read()
    listed = re.search(r"^boost_libs = \[(.*?)^\]", text, re.MULTILINE | re.DOTALL)
    if listed is None:
        raise SystemExit("submodules: external/meson.build has no boost_libs list")
    return re.findall(r"^\s*'([^']+)'", listed.group(1), re.MULTILINE)


def update(directory: str, paths: list[str], jobs: int) -> None:
    command = ["git", "-C", directory, "submodule", "update", "--init", "--depth", "1", "--jobs", str(jobs), "--"]
    print("+", " ".join(command + paths), flush=True)
    if subprocess.run(command + paths, check=False).returncode != 0:
        raise SystemExit(f"submodules: fetching the submodules of {os.path.relpath(directory, ROOT)} failed")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jobs", type=int, default=8, help="submodules fetched at once (default 8)")
    options = parser.parse_args()

    update(ROOT, [], options.jobs)
    nested = dict(NESTED)
    nested["external/boost"] = ["libs/" + library for library in boost_libraries()]
    for submodule, paths in sorted(nested.items()):
        update(os.path.join(ROOT, submodule), paths, options.jobs)
    return 0


if __name__ == "__main__":
    sys.exit(main())
