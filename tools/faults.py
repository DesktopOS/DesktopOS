#!/usr/bin/env python3
"""Resolve user faults in a captured log to functions and source lines using .dbg files.
Recognize deliberate test faults separately. Use debug files from the same build:
    tools/faults.py out/aarch64/test/run.log
The report format and how libraries are located are described in library/loader.md."""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys

from layout import ARCHITECTURES, OUT, ROOT, build_directory

# The kernel's formatter prints a null pointer as "(nullptr)" rather than 0x0.
ADDRESS = r"(?:0x[0-9a-f]+|\(nullptr\))"

# Where the faulting instruction is, as the kernel appends it after the program counter: an object the Loader labelled
# its reservation with and the offset into it, an unlabelled reservation, or nowhere. Optional, so a log from before
# the kernel said this still reads.
WHERE = (
    r"(?: in (?P<object>[^\s,()]+)\+(?P<offset>0x[0-9a-f]+)"
    r"| in reservation (?P<reservation>" + ADDRESS + "-" + ADDRESS + ")"
    r"| (?P<outside>outside any reservation))?"
)

# Where the fault address is, in the same forms: "thread-stacks+0x1ff000" or "heap+0x40" says what memory was touched,
# and a fault in a stack's guard pages is a stack overflow.
TOUCHED = r"(?P<touched> in [^\s(),]+\+0x[0-9a-f]+| in reservation \S+| outside any reservation)?"

# A page fault. x86-64 says rip and aarch64 says pc.
FAULT = re.compile(
    r"Page fault in process (?P<process>\d+) \((?P<name>[^)]+)\) at (?P<at>" + ADDRESS + ")" + TOUCHED + " "
    r"\((?:rip|pc) (?P<pc>" + ADDRESS + ")" + WHERE + r",\s*(?P<how>[^)]*)\)"
)

# Any other exception that ends a process: an invalid opcode, a general protection fault, an alignment fault, or a
# software exception a program raised (abort() raises one). There is no fault address, so the exception's name stands in
# for it. A software exception's syndrome is the code it was raised with.
EXCEPTION = re.compile(
    r"(?P<how>[A-Z][\w ]*?) in process (?P<process>\d+) \((?P<name>[^)]+)\) at (?:(?:rip|pc) )?"
    r"(?P<pc>" + ADDRESS + ")" + WHERE + r" \((?:error|syndrome) (?P<code>[0-9a-f]+)\)"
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

# The children that call code written to read/write memory, which fault at an address in the heap or a reservation
# rather than in a function. Each logs the address it is about to call, and a fault fetching from it was the point.
CALLED = re.compile(r"Calling .* memory at (0x[0-9a-f]+); the kernel should end this process")

# The children that raise a software exception, whose program counter is in the base library's system call stub rather
# than in a function of the suite. Each logs the code it raises first, and a software exception with that code was the
# point.
RAISED = re.compile(r"Raising software exception (\d+); the kernel should end this process")

# The rest, recognized by the function running rather than the address. The suite names every child it expects to fault
# with a name ending in Child (see apps/testsuite/testsuite.cpp), so the symbol says whether a fault was the point of a
# test or the reason it failed.
DELIBERATE = re.compile(r"Child\([^)]*\)")


# How the compiler names the frame holding a trap's reason; see describe.
TRAP_REASON = "__clang_trap_msg$"


def symbolizer() -> str | None:
    # The copy beside the compiler the images were built with reads its debug data best.
    built = os.path.join(ROOT, "build", "toolchain", "install", "bin", "llvm-symbolizer")
    if os.path.exists(built):
        return built

    found = shutil.which("llvm-symbolizer")
    if found:
        return found

    # Not on the PATH in a default install.
    for guess in ("/opt/homebrew/opt/llvm/bin/llvm-symbolizer", "/usr/local/opt/llvm/bin/llvm-symbolizer"):
        if os.path.exists(guess):
            return guess

    return None


class DebugFiles:
    """The .dbg files under a build directory, by the name of the object each describes.

    Executables and the Python extensions sit at the top of the build directory, and ported libraries such as Mesa's
    beside where they were built, so the whole tree is searched. Only once, and only when a fault needs it.

    A log from the test media ran the checked build of each program and library that has one, test-<name>; see
    trap_sanitizer_flags in meson.build."""

    def __init__(self, directory: str, testing: bool = False):
        self.directory = directory
        self.testing = testing
        self.found: dict[str, str] | None = None

    def find(self, name: str) -> str | None:
        # A label is the object's soname, or for an object without one the path it was opened by.
        name = os.path.basename(name)

        # Most faults are in executables, which are at the top.
        if self.testing:
            beside = os.path.join(self.directory, "test-" + name + ".dbg")
            if os.path.exists(beside):
                return beside

        beside = os.path.join(self.directory, name + ".dbg")
        if os.path.exists(beside):
            return beside

        if self.found is None:
            self.found = {}
            for parent, _, files in os.walk(self.directory):
                for file in files:
                    if file.endswith(".dbg"):
                        self.found.setdefault(file[: -len(".dbg")], os.path.join(parent, file))

        if self.testing and "test-" + name in self.found:
            return self.found["test-" + name]

        return self.found.get(name)


def describe(tool: str, debug: str, address: str) -> str:
    """The function and source line at `address` in `debug`, whose source files are named relative to the
    repository (building.md#file-names)."""
    result = subprocess.run([tool, "--obj=" + debug, address], capture_output=True, text=True, check=False)

    lines = [line.strip() for line in result.stdout.splitlines() if line.strip()]
    if len(lines) < 2 or lines[0] == "??":
        return "no symbol"

    def where(location: str) -> str:
        path, line = location.split(":")[:2]
        return os.path.relpath(os.path.join(ROOT, path), ROOT) + ":" + line

    # A failed undefined behavior check: the compiler records the check it was in a frame of its own at line zero,
    # whose caller is the code that failed it.
    if lines[0].startswith(TRAP_REASON) and len(lines) >= 4:
        return lines[2] + "  " + where(lines[3]) + "  (" + lines[0].split("$")[-1] + ")"

    return lines[0] + "  " + where(lines[1])


def locate(fault: re.Match) -> tuple[str, str]:
    """The object a fault's program counter is in, and the address to read that object's debug file at."""

    # The Loader labels each object with its load bias, so the offset is already the object's own address, for an
    # executable at its link address as much as for a library.
    if fault.group("object"):
        return fault.group("object"), fault.group("offset")

    # No label: the executable as the kernel's own loader placed it (the Loader itself), or a log from before labels.
    # Either way the executable is the best guess, at the address as it stands.
    return fault.group("name"), fault.group("pc")


# The labels the base library and the Loader give memory that holds data rather than an object's code. See
# library/base/memory.cpp and services/loader/image.cpp.
DATA = ("heap", "guarded-heap", "stack", "thread-stacks")


def resolve(tool: str | None, files: DebugFiles, fault: re.Match) -> str:
    if fault.group("pc") == "(nullptr)":
        return "a call through a null pointer"

    if fault.group("outside"):
        return f"pc {fault.group('pc')}, outside anything placed; a jump to a bad address"

    if fault.group("reservation"):
        return f"pc {fault.group('pc')}, in unlabelled memory {fault.group('reservation')}"

    if fault.group("object") in DATA:
        return f"pc {fault.group('pc')}, in {fault.group('object')}+{fault.group('offset')}; executing data"

    name, address = locate(fault)
    debug = files.find(name)
    if not tool or not debug:
        return f"{name}+{address}, and no {os.path.basename(name)}.dbg to read it with"

    return f"{os.path.basename(name)}+{address}  " + describe(tool, debug, address)


def match(line: str) -> re.Match | None:
    return FAULT.search(line) or EXCEPTION.search(line)


def self_test() -> int:
    """Checks the patterns against one line of each form the kernel prints. Needs no build or symbolizer."""

    cases = (
        (
            "arch/x86_64/paging.cpp <725>: Page fault in process 12 (vkpresent) at (nullptr) outside any reservation "
            "(rip 0x100012e33d4 in libvulkan_radeon.so+0xcca3d4, not present read user)",
            ("vkpresent", "(nullptr)", "libvulkan_radeon.so", "0xcca3d4", "not present read user"),
        ),
        (
            "Page fault in process 30 (Compositor) at 0x11000200ff8 in thread-stacks+0x200ff8 "
            "(rip 0x40a000 in Compositor+0x40a000, protection write user)",
            ("Compositor", "0x11000200ff8", "Compositor", "0x40a000", "protection write user"),
        ),
        (
            "Page fault in process 31 (zsh) at 0x10000000040 in heap+0x40 (pc 0x10000000040 in heap+0x40, "
            "permission fault at level 3, fetch)",
            ("zsh", "0x10000000040", "heap", "0x40", "permission fault at level 3, fetch"),
        ),
        (
            "arch/aarch64/exception.cpp <221>: Page fault in process 7 (TestSuite) at 0x7e50 "
            "(pc 0x10000041234 in libtestplugin.so+0x1234, Translation fault at level 0, write)",
            ("TestSuite", "0x7e50", "libtestplugin.so", "0x1234", "Translation fault at level 0, write"),
        ),
        (
            "Page fault in process 3 (Shell) at 0x10 (rip 0x44a9c3 in Shell+0x44a9c3, not present read user)",
            ("Shell", "0x10", "Shell", "0x44a9c3", "not present read user"),
        ),
        (
            "Page fault in process 124 (Child) at 0x10000 (rip 0x10000 outside any reservation, not present read user"
            " fetch)",
            ("Child", "0x10000", None, None, "not present read user fetch"),
        ),
        (
            "Page fault in process 124 (Child) at 0x10000 (rip 0x10000, not present read user fetch)",
            ("Child", "0x10000", None, None, "not present read user fetch"),
        ),
        (
            "Invalid opcode exception in process 9 (python) at rip 0x1000002a000 in array.cpython-315-x86_64-desktop.so"
            "+0x2000 (error 0)",
            ("python", None, "array.cpython-315-x86_64-desktop.so", "0x2000", "Invalid opcode exception"),
        ),
        (
            "Undefined instruction in process 9 (zsh) at pc 0x401000 in reservation 0x400000-0x480000 "
            "(syndrome 2000000)",
            ("zsh", None, None, None, "Undefined instruction"),
        ),
        (
            "Software exception in process 1647 (TestSuite) at pc 0x1f4f8b in libbase.so+0x93f8b (syndrome 8)",
            ("TestSuite", None, "libbase.so", "0x93f8b", "Software exception"),
        ),
    )

    failures = 0
    for line, expected in cases:
        fault = match(line)
        got = (
            (
                fault.group("name"),
                fault.groupdict().get("at"),
                fault.group("object"),
                fault.group("offset"),
                fault.group("how"),
            )
            if fault
            else None
        )

        if got != expected:
            print(f"Expected {expected} from:\n    {line}\nbut read {got}")
            failures += 1

    print("Self-test failed." if failures else "Self-test passed.")
    return 1 if failures else 0


def debug_directory(log: str) -> str:
    """Where the .dbg files describing `log` are: the build of its architecture for a log tools/run.py kept in
    out/<arch>/<mode>, and otherwise the directory holding it."""
    directory = os.path.realpath(os.path.dirname(os.path.abspath(log)))
    parts = os.path.relpath(directory, os.path.realpath(OUT)).split(os.sep)
    if len(parts) == 2 and parts[0] in ARCHITECTURES:
        return build_directory(parts[0])
    return directory


def log_is_from_test_media(log: str) -> bool:
    """Whether `log` is one tools/run.py kept in out/<arch>/test, which ran the programs' test builds."""
    directory = os.path.realpath(os.path.dirname(os.path.abspath(log)))
    parts = os.path.relpath(directory, os.path.realpath(OUT)).split(os.sep)
    return len(parts) == 2 and parts[0] in ARCHITECTURES and parts[1] == "test"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", nargs="?", help="a run.log captured by tools/run.py --headless")
    parser.add_argument(
        "--directory",
        help="the build directory whose .dbg files to use (default: the build that made what the log ran)",
    )
    parser.add_argument("--all", action="store_true", help="include the faults the suite makes on purpose")
    parser.add_argument("--self-test", action="store_true", help="check the patterns against sample lines and exit")
    arguments = parser.parse_args()

    if arguments.self_test:
        return self_test()

    if not arguments.log:
        parser.error("a log is required")

    files = DebugFiles(arguments.directory or debug_directory(arguments.log), log_is_from_test_media(arguments.log))
    tool = symbolizer()
    if not tool:
        print("llvm-symbolizer was not found; addresses are printed unresolved.", file=sys.stderr)

    with open(arguments.log, encoding="utf-8", errors="replace") as log:
        lines = log.readlines()

    # A child's line can reach the log after the kernel's report of the fault it announced.
    called = {calling.group(1) for line in lines if (calling := CALLED.search(line))}
    raised = {int(raising.group(1)) for line in lines if (raising := RAISED.search(line))}

    killed = set()
    unexpected = 0

    for line in lines:
        victim = KILLED.search(line)
        if victim:
            killed.add(victim.group(1))
            continue

        fault = match(line)
        if not fault:
            continue

        process, name = fault.group("process"), fault.group("name")
        at = fault.groupdict().get("at")
        where = resolve(tool, files, fault)

        software = fault.group("how") == "Software exception" and int(fault.group("code"), 16) in raised
        deliberate = (
            (name, at) in EXPECTED or process in killed or at in called or software or bool(DELIBERATE.search(where))
        )

        if deliberate and not arguments.all:
            continue

        if not deliberate:
            unexpected += 1

        note = " (the suite meant this one)" if deliberate else ""
        touched = fault.groupdict().get("touched") or ""
        print(f"{name} ({process}){' at ' + at + touched if at else ''}, {fault.group('how')}{note}")
        print("    " + where)

    if not unexpected and not arguments.all:
        print("No unexpected faults.")

    # Always zero: this reports on a log; whether the run failed is run.py's decision.
    return 0


if __name__ == "__main__":
    sys.exit(main())
