#!/usr/bin/env python3
"""Copy what the build made for one mode into out/<arch>/<mode>, where tools/run.py boots it and a person finds it.
The build runs this for its <mode>-system target, and for <mode>-usb and <mode>-ramdisk, on every build.

    stage.py --directory OUT --state STATE --stamp STAMP [--product NAME=FILE]... [--volume NAME=FILE]...

A product is a file only the build changes, such as Boot.disk or Desktop.img. Its copy is replaced whenever the build's
file has changed since it was copied, or the copy has: tools/run.py writes each run's kernel command line into its copy
of a boot disk, which the next build replaces.

A volume is a file the machine writes to, such as Data.img. Its copy is made when there is none, and replaced only when
the build has made a new one, which discards what was written to the old. A copy staged by nothing, such as a data
volume moved here by hand, is kept until then.

Copies are clones where the file system can make them, as APFS can, so copying an image takes no time or space until
one of the two is written. Each replaces the old file rather than rewriting it, so a QEMU still running keeps the file
it opened. See building.md#the-build-directories."""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile


def identity(path: str) -> list[int]:
    status = os.stat(path)
    return [status.st_size, status.st_mtime_ns, status.st_ino]


def copy(source: str, destination: str) -> None:
    descriptor, temporary = tempfile.mkstemp(
        dir=os.path.dirname(destination), prefix="." + os.path.basename(destination)
    )
    os.close(descriptor)
    try:
        # Cloned where the file system can: cp -c on APFS, which fails on one that cannot, and --reflink on Linux, which
        # then copies, leaving a disk image's holes as holes.
        clone = ["-c"] if sys.platform == "darwin" else ["--reflink=auto", "--sparse=auto"]
        if subprocess.run(["cp", *clone, source, temporary], capture_output=True).returncode:
            shutil.copyfile(source, temporary)
        os.chmod(temporary, 0o644)
        os.replace(temporary, destination)
    except BaseException:
        if os.path.exists(temporary):
            os.remove(temporary)
        raise


def pairs(entries: list[str]) -> list[tuple[str, str]]:
    result = []
    for entry in entries:
        name, _, source = entry.partition("=")
        if not name or not source or "/" in name:
            raise SystemExit(f"stage: {entry!r} is not NAME=FILE")
        result.append((name, source))
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--directory", required=True, help="the mode's directory under out/")
    parser.add_argument("--state", required=True, help="what was last copied, kept in the build directory")
    parser.add_argument("--stamp", required=True)
    parser.add_argument("--product", action="append", default=[], metavar="NAME=FILE")
    parser.add_argument("--volume", action="append", default=[], metavar="NAME=FILE")
    arguments = parser.parse_args()

    os.makedirs(arguments.directory, exist_ok=True)
    try:
        with open(arguments.state, encoding="utf-8") as reading:
            state = json.load(reading)
    except (OSError, ValueError):
        state = {}

    for kind, entries in (("product", arguments.product), ("volume", arguments.volume)):
        for name, source in pairs(entries):
            destination = os.path.join(arguments.directory, name)
            built = identity(source)
            last = state.get(name, {})
            present = os.path.exists(destination)
            if not present:
                stale = True
            elif kind == "product":
                stale = last.get("source") != built or last.get("copy") != identity(destination)
            else:
                stale = "source" in last and last["source"] != built
            if stale:
                copy(source, destination)
            if stale or name not in state:
                state[name] = {"source": built, "copy": identity(destination)}

    with open(arguments.state, "w", encoding="utf-8") as writing:
        json.dump(state, writing, indent=2)
    with open(arguments.stamp, "w", encoding="utf-8"):
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
