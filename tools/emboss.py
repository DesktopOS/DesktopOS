#!/usr/bin/env python3
"""Runs Emboss's compiler, external/emboss/embossc, with the tree's own clang-format.

Emboss formats the C++ headers it generates with clang-format, which it finds through the
`clang_format` package from PyPI (external/emboss/compiler/back_end/cpp/clang_format_path.py).
This supplies that package's one function instead, so generating needs nothing installed:

    tools/emboss.py --clang-format PATH -- EMBOSSC_ARGUMENTS...

The build runs it for the packet definitions Sapphire uses; see drivers/bluetooth/sapphire.
"""

import argparse
import os
import runpy
import sys
import types

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--clang-format", required=True, help="the clang-format to format with")
    parser.add_argument("arguments", nargs=argparse.REMAINDER, help="embossc's arguments, after --")
    options = parser.parse_args()
    arguments = options.arguments[1:] if options.arguments[:1] == ["--"] else options.arguments

    module = types.ModuleType("clang_format")
    module.get_executable = lambda name: options.clang_format
    sys.modules["clang_format"] = module

    embossc = os.path.join(ROOT, "external", "emboss", "embossc")
    sys.argv = [embossc, *arguments]
    runpy.run_path(embossc, run_name="__main__")


if __name__ == "__main__":
    main()
