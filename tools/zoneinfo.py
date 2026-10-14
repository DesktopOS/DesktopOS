#!/usr/bin/env python3
"""Compile the IANA time zone database into the tree installed at /Desktop/Data/Zoneinfo.

    zoneinfo.py ZIC SOURCE DIRECTORY STAMP

ZIC is the zic built from SOURCE, the tz submodule. DIRECTORY is emptied and refilled with a TZif
file per zone and per backward-compatible name, in zic's compact (-b slim) form, and the tables
describing the zones. STAMP is written last, so the build has a file to depend on. See
ports/tz/README.md.
"""

from __future__ import annotations

import re
import shutil
import subprocess
import sys
from pathlib import Path

# The Makefile's TDATA for the main data form: every region, the Etc zones, the Factory zone and
# the backward-compatible links. backzone is left out, as the Makefile leaves it out by default.
DATA = [
    "africa",
    "antarctica",
    "asia",
    "australasia",
    "europe",
    "northamerica",
    "southamerica",
    "etcetera",
    "factory",
    "backward",
]

# Tables installed beside the zones: which zones cover which countries, with their coordinates and
# comments, and the countries' names. A zone picker reads them.
TABLES = ["zone1970.tab", "zonenow.tab", "iso3166.tab"]


def release(source: Path) -> str:
    """The release named by the first entry in NEWS, such as 2026e."""
    for line in (source / "NEWS").read_text().splitlines():
        match = re.match(r"Release (\d{4}[a-z]+) ", line)
        if match:
            return match.group(1)
    raise RuntimeError("tz NEWS names no release")


def main() -> int:
    if len(sys.argv) != 5:
        print(__doc__, file=sys.stderr)
        return 2

    zic, source, directory, stamp = (Path(argument) for argument in sys.argv[1:])
    if directory.exists():
        shutil.rmtree(directory)
    directory.mkdir(parents=True)

    subprocess.run(
        [str(zic), "-b", "slim", "-d", str(directory)] + [str(source / name) for name in DATA],
        check=True,
    )
    for name in TABLES:
        shutil.copyfile(source / name, directory / name)
    (directory / "+VERSION").write_text(release(source) + "\n")

    stamp.write_text(release(source) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
