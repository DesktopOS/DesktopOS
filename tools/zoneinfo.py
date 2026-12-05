#!/usr/bin/env python3
"""Compile the IANA time zone database into the tree installed at /Desktop/Data/Zoneinfo.

    zoneinfo.py ZIC SOURCE DIRECTORY STAMP

ZIC is the zic built from SOURCE, the tz submodule. DIRECTORY is emptied and refilled with a TZif
file per zone and per backward-compatible name, in zic's compact (-b slim) form, the tables
describing the zones, and the text form libc++ reads, tzdata.zi with leap-seconds.list. STAMP is
written last, so the build has a file to depend on. See ports/tz/README.md.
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
# comments, and the countries' names, which a zone picker reads; and the leap seconds, which libc++
# reads with tzdata.zi.
TABLES = ["zone1970.tab", "zonenow.tab", "iso3166.tab", "leap-seconds.list"]


def release(source: Path) -> str:
    """The release named by the first entry in NEWS, such as 2026e."""
    for line in (source / "NEWS").read_text().splitlines():
        match = re.match(r"Release (\d{4}[a-z]+) ", line)
        if match:
            return match.group(1)
    raise RuntimeError("tz NEWS names no release")


def text_form(source: Path, release_name: str) -> str:
    """tzdata.zi, as the Makefile makes it for the main data form: ziguard.awk over the data, then
    zishrink.awk over that. Run in SOURCE with relative names, as the Makefile is, since the names
    reach the file's comments."""
    awk = shutil.which("awk")
    if not awk:
        raise RuntimeError("tzdata.zi needs awk")
    main_form = subprocess.run(
        [awk, "-v", "DATAFORM=main", "-v", "PACKRATDATA=", "-v", "PACKRATLIST=", "-f", "ziguard.awk", *DATA],
        cwd=source,
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    return subprocess.run(
        [
            awk,
            "-v",
            "dataform=main",
            "-v",
            "deps=" + " ".join(["ziguard.awk", *DATA, "zishrink.awk"]),
            "-v",
            "redo=posix_only",
            "-v",
            "version=" + release_name,
            "-f",
            "zishrink.awk",
        ],
        cwd=source,
        input=main_form,
        check=True,
        capture_output=True,
        text=True,
        env={"LC_ALL": "C", "PATH": "/usr/bin:/bin"},
    ).stdout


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
    (directory / "tzdata.zi").write_text(text_form(source, release(source)))

    stamp.write_text(release(source) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
