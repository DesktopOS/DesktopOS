"""How much the build machine runs at once, from its processors and its memory.

Ninja's default is a few more jobs than there are processors, which suits compiles of a few hundred MB. Steps that take
gigabytes each, such as linking clang, are limited by memory as well, and by how much of it on this machine rather than
by a count chosen for another."""

from __future__ import annotations

import os

GB = 1 << 30


def processors() -> int:
    """The processors this process may run on."""
    if hasattr(os, "sched_getaffinity"):
        return len(os.sched_getaffinity(0))
    return os.cpu_count() or 1


def memory() -> int:
    """The machine's memory in bytes."""
    return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES")


def jobs(gb_each: float, reserved_gb: float = 4) -> int:
    """How many steps taking `gb_each` GB to run at once: as many as fit in the memory past `reserved_gb`, which is left
    for everything else, up to one for each processor, and at least one.

    Firmware and the kernel keep some of what is installed, so a machine's memory is rounded up to a whole GB."""
    available = -(-memory() // GB) - reserved_gb
    return max(1, min(processors(), int(available / gb_each)))
