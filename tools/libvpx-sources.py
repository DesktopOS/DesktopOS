#!/usr/bin/env python3
"""Print the sources of libvpx's lists in Chromium's libvpx_srcs.gni, one a line, relative to libvpx's
own tree, for ports/libvpx/meson.build.

    libvpx-sources.py GNI LIST [LIST...]

The file is a list of assignments, `name = [ "//third_party/libvpx/source/libvpx/...", ... ]`, which
Chromium's generate_gni.sh writes from libvpx's own makefiles for each configuration. Only C,
assembly and NASM sources are printed, not headers. A list that is not in the file stops this, so a
renamed one is noticed. See ports/libvpx/README.md."""

import re
import sys
from pathlib import Path

PREFIX = "//third_party/libvpx/source/libvpx/"


def main() -> int:
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    text = Path(sys.argv[1]).read_text(encoding="utf-8")
    lists = {
        match.group(1): re.findall(r'"([^"]+)"', match.group(2))
        for match in re.finditer(r"^(\w+)\s*=\s*\[(.*?)\]", text, re.MULTILINE | re.DOTALL)
    }
    for name in sys.argv[2:]:
        if name not in lists:
            sys.exit(f"{name} is not in {sys.argv[1]}")
        for path in lists[name]:
            if not path.startswith(PREFIX):
                sys.exit(f"{path} is not in libvpx's tree")
            if path.endswith((".c", ".asm", ".S")):
                print(path[len(PREFIX) :])
    return 0


if __name__ == "__main__":
    sys.exit(main())
