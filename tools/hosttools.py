"""Where the build machine's package manager puts what the tools run, and how to install what is missing.

Homebrew on macOS, and apt on Linux, whose names are the ones README.md#build-it installs."""

from __future__ import annotations

import os
import shutil
import sys

# Searched after PATH, since a Mac's noninteractive shells often lack Homebrew's directories, and a Linux user's the
# superuser's.
DIRECTORIES = (
    ("/opt/homebrew/bin", "/opt/homebrew/sbin", "/usr/local/bin", "/usr/local/sbin")
    if sys.platform == "darwin"
    else ("/usr/local/bin", "/usr/bin", "/usr/local/sbin", "/usr/sbin")
)


def find(*names: str) -> str | None:
    """The first of `names` installed on this machine, as a path."""
    for name in names:
        found = shutil.which(name) or shutil.which(name, path=os.pathsep.join(DIRECTORIES))
        if found:
            return found
    return None


def install(homebrew: str, apt: str | None = None) -> str:
    """The command that installs a package, which apt may name differently from Homebrew."""
    return f"brew install {homebrew}" if sys.platform == "darwin" else f"sudo apt install {apt or homebrew}"
