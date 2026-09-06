#!/usr/bin/env python3
"""Names the code behind every user fault a run printed.

The kernel says where a process faulted and what it was running:

    Page fault in process 28 (DesktopFs) at 0x1 (pc 0xde5cc, translation fault at level 3, read)

That is enough to find the bug and not enough to read, because the two numbers are addresses in a
program nobody has in front of them. This puts the process name together with the `.dbg` file beside
the build and prints the function and line instead.

It exists for the faults nobody meant. A run that fails once in forty is one console log and no
second chance at it, so the answer has to come out of the log that was captured rather than out of
the next reproduction -- and the addresses stop meaning anything the moment the tree is rebuilt.

The suite's own deliberate faults are recognised and marked, so what is left in the output is what
went wrong:

    tools/faults.py build-aarch64/run.log
"""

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

# What the test suite faults on purpose, which is most of what a passing run prints. Each is a child
# the suite starts to watch it die: see apps/test/test.cpp. Anything else is worth looking at.
EXPECTED = (
    ("Child", "0x10000"),
    ("Doomed", "0x10000"),
    ("Churn", "0x10000"),
)

# The one deliberate fault that is not at a fixed address: the child the out-of-memory sweep ends,
# which faults whereever it had got to. Recognised by the line above it rather than by its own.
KILLED = re.compile(r"Out of memory: ending process (\d+)")

# And the rest of them, recognised by what they are running rather than by where they are. The suite
# gives every child it means to see fault a name ending in Child -- see apps/test/test.cpp -- so the
# symbol is what says whether a fault was the point of the test or the reason it failed.
DELIBERATE = re.compile(r"Child\(\)")


def symbolizer() -> str | None:
    found = shutil.which("llvm-symbolizer")
    if found:
        return found

    # Not on the path in a default install, and the one beside the compiler is the one that reads
    # what the compiler wrote.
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

    # Zero either way. This reports on a log; whether the run was a failure is run.py's answer.
    return 0


if __name__ == "__main__":
    sys.exit(main())
