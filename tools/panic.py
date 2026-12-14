#!/usr/bin/env python3
"""Name the kernel code in a panic's report: its instruction pointer, return addresses and stack trace, the other
processors' frames, and the kernel stacks of a thread report (kernel/watchdog.md#a-stopped-user-space). Reads a
captured console or what `logview -p` printed, and writes it back with each address's function and line under it:
    tools/panic.py --arch x86_64 panic.txt
The report's addresses are where the kernel was linked, so Kernel.dbg must be from the build that panicked."""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys

from faults import symbolizer
from layout import ARCHITECTURES, MODES, build_directory

# The kernel is linked in the top 2 GB, so a smaller address is a user one, which this leaves alone.
KERNEL_BASE = 0xFFFFFFFF80000000

# A line holding one address: a return address of the panic's own ("  0x... (3 times)"), a trap frame's instruction
# pointer or link register, or another processor's frame.
SINGLE = (
    (re.compile(r"^\s+0x(?P<address>[0-9a-f]{16})(?: \(\d+ times\))?$"), True),
    (re.compile(r"^(?:Instruction pointer|Link register): 0x(?P<address>[0-9a-f]{16})$"), False),
    (re.compile(r"^CPU \d+: RIP (?P<address>[0-9a-f]+) "), False),
)

# A thread report's stacks: the header gives the high half that each address leaves off, and each line is the
# address a thread was switched out at followed by the return addresses above it.
STACKS = re.compile(r"Kernel\.dbg's addresses less (?P<high>[0-9a-f]+):")
STACK = re.compile(r"^(?P<number>\d+): (?P<addresses>[0-9a-f]{8}(?: [0-9a-f]{8})*)$")


def describe(tool: str, kernel: str, addresses: list[int]) -> list[str]:
    """Each address's frames, innermost first, as "function file:line" joined by " <- "."""
    if not addresses:
        return []
    output = subprocess.run(
        [tool, "--obj=" + kernel, "--functions=short"],
        input="".join(f"0x{address:x}\n" for address in addresses),
        capture_output=True,
        text=True,
        check=True,
    ).stdout
    described = []
    for block in output.strip("\n").split("\n\n"):
        lines = block.split("\n")
        frames = [f"{lines[index]} {os.path.basename(lines[index + 1])}" for index in range(0, len(lines) - 1, 2)]
        described.append(" <- ".join(frames))
    return described


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("log", nargs="?", help="the report (default: standard input)")
    parser.add_argument("--arch", choices=ARCHITECTURES, help="the architecture whose Kernel.dbg to read")
    parser.add_argument("--mode", choices=MODES, default="production", help="the build's mode (production)")
    parser.add_argument("--kernel", help="the Kernel.dbg to read, in place of the build directory's")
    arguments = parser.parse_args()

    kernel = arguments.kernel
    if not kernel:
        if not arguments.arch:
            parser.error("give --arch or --kernel")
        kernel = os.path.join(build_directory(arguments.arch), "kernel", arguments.mode + "-Kernel.dbg")
    if not os.path.exists(kernel):
        print(f"{kernel} does not exist.", file=sys.stderr)
        return 1
    tool = symbolizer()
    if not tool:
        print("llvm-symbolizer was not found.", file=sys.stderr)
        return 1

    with open(arguments.log, errors="replace") if arguments.log else sys.stdin as source:
        lines = source.read().splitlines()

    # Each line's addresses, and whether each is a return address, which is looked up one byte back so that it names
    # the call rather than whatever follows it.
    found: list[list[tuple[int, bool]]] = []
    high = None
    for line in lines:
        addresses: list[tuple[int, bool]] = []
        if match := STACKS.search(line):
            high = int(match.group("high"), 16)
        elif high is not None and (match := STACK.match(line)):
            words = [high + int(word, 16) for word in match.group("addresses").split()]
            addresses = [(words[0], False)] + [(word, True) for word in words[1:]]
        else:
            for pattern, returns in SINGLE:
                if (match := pattern.match(line)) and int(match.group("address"), 16) >= KERNEL_BASE:
                    addresses = [(int(match.group("address"), 16), returns)]
                    break
        found.append(addresses)

    described = iter(
        describe(tool, kernel, [address - 1 if returns else address for each in found for address, returns in each])
    )
    for line, addresses in zip(lines, found):
        print(line)
        for address, _ in addresses:
            print(f"      {address:x}  {next(described)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
