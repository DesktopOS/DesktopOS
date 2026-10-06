"""One build at a time in a build directory.

Ninja does not lock its build directory. Two builds running in one append to the same .ninja_deps; their records
interleave, and the next build that loads the log truncates it at the first bad record. Every object compiled after
that point loses its header dependencies and is rebuilt, which after a long session is most of the tree. The tools that
run ninja hold this lock for as long as they configure and build, so a second one waits for the first. A plain `ninja`
run beside one of them is not covered."""

from __future__ import annotations

import contextlib
import fcntl
import os
import sys
from collections.abc import Iterator

LOCK = ".build.lock"


@contextlib.contextmanager
def locked(directory: str) -> Iterator[None]:
    os.makedirs(directory, exist_ok=True)
    # Opened for reading, which flock allows, so a lock file the root-run network boot server created still opens.
    descriptor = os.open(os.path.join(directory, LOCK), os.O_RDONLY | os.O_CREAT, 0o644)
    try:
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            print(f"Waiting for another build in {directory} to finish.", file=sys.stderr, flush=True)
            fcntl.flock(descriptor, fcntl.LOCK_EX)
        yield
    finally:
        os.close(descriptor)
