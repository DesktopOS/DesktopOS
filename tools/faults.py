#!/usr/bin/env python3
"""Resolve user faults in a captured log to functions and source lines using .dbg files.
Recognize deliberate test faults separately. Use debug files from the same build:
    tools/faults.py build-aarch64/run.log"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

FAULT = re.compile(
    r"Page fault in process (\d+) \((?P<name>[^)]+)\) at (?P<at>0x[0-9a-f]+) "
    r"\(pc (?P<pc>0x[0-9a-f]+), (?P<how>[^)]*)\)"
)

# Deliberate faults from the test suite, which make up most of the faults a passing run prints. Each is a child the
# suite starts in order to watch it die; see apps/testsuite/testsuite.cpp. Any other fault is worth investigating.
EXPECTED = (
    ("Child", "0x10000"),
    ("Doomed", "0x10000"),
    ("Churn", "0x10000"),
)

# The one deliberate fault without a fixed address: the child the out-of-memory sweep ends, which faults wherever it
# was. Recognized by the preceding line rather than its own.
KILLED = re.compile(r"Out of memory: ending process (\d+)")

# The rest, recognized by the function running rather than the address. The suite names every child it expects to fault
# with a name ending in Child (see apps/testsuite/testsuite.cpp), so the symbol says whether a fault was the point of a
# test or the reason it failed.
DELIBERATE = re.compile(r"Child\(\)")


def symbolizer() -> str | None:
    found = shutil.which("llvm-symbolizer")
    if found:
        return found

    # Not on the PATH in a default install, and the copy beside the compiler matches the compiler's output.
    for guess in ("/opt/homebrew/opt/llvm/bin/llvm-symbolizer", "/usr/local/opt/llvm/bin/llvm-symbolizer"):
        if os.path.exists(guess):
            return guess

    return None


def describe(tool: str, debug: str, address: str) -> str:
    result = subprocess.run([tool, "--obj=" + debug, address], capture_output=True, text=True, check=False)

    lines = [line.strip() for line in result.stdout.splitlines() if line.strip()]
    if len(lines) < 2 or lines[0] == "??":
        return "no symbol"

    return lines[0] + "  " + os.path.relpath(lines[1].split(":")[0], ROOT) + ":" + lines[1].split(":")[1]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", help="a run.log captured by tools/run.py --headless")
    parser.add_argument(
        "--directory",
        help="where the .dbg files are (default: the build directory beside the log)",
    )
    parser.add_argument("--all", action="store_true", help="include the faults the suite makes on purpose")
    arguments = parser.parse_args()

    directory = arguments.directory or os.path.dirname(os.path.abspath(arguments.log))
    tool = symbolizer()
    if not tool:
        print("llvm-symbolizer was not found; addresses are printed unresolved.", file=sys.stderr)

    killed = set()
    unexpected = 0

    with open(arguments.log, encoding="utf-8", errors="replace") as log:
        for line in log:
            victim = KILLED.search(line)
            if victim:
                killed.add(victim.group(1))
                continue

            fault = FAULT.search(line)
            if not fault:
                continue

            process, name = fault.group(1), fault.group("name")

            debug = os.path.join(directory, name + ".dbg")
            where = (
                describe(tool, debug, fault.group("pc"))
                if tool and os.path.exists(debug)
                else f"pc {fault.group('pc')}, and no {name}.dbg to read it with"
            )

            deliberate = (name, fault.group("at")) in EXPECTED or process in killed or bool(DELIBERATE.search(where))

            if deliberate and not arguments.all:
                continue

            if not deliberate:
                unexpected += 1

            note = " (the suite meant this one)" if deliberate else ""
            print(f"{name} ({process}) at {fault.group('at')}, {fault.group('how')}{note}")
            print("    " + where)

    if not unexpected and not arguments.all:
        print("No unexpected faults.")

    # Always zero: this reports on a log; whether the run failed is run.py's decision.
    return 0


if __name__ == "__main__":
    sys.exit(main())
