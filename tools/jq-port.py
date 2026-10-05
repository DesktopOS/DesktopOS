#!/usr/bin/env python3
"""Resolve jq's upstream sources and generate its DesktopOS build inputs."""

from __future__ import annotations

import argparse
import json
import re
import subprocess
from pathlib import Path


def sources(root: Path, variable: str) -> list[Path]:
    text = (root / "Makefile.am").read_text().replace("\\\n", " ")
    match = re.search(rf"^{variable}\s*=\s*(.*)$", text, re.MULTILINE)
    if not match:
        raise RuntimeError(f"{root}/Makefile.am no longer defines {variable}")
    return [root / name for name in match[1].split() if name.endswith(".c")]


def generate(root: Path, outputs: list[Path]) -> None:
    builtin, version, options, main = outputs
    data = (root / "src/builtin.jq").read_bytes()
    builtin.write_text(
        "\n".join(",".join(str(byte) for byte in data[i : i + 16]) + "," for i in range(0, len(data), 16)) + "\n"
    )
    release = subprocess.check_output(["sh", str(root / "scripts/version")], text=True).strip()
    version.write_text(f"#define JQ_VERSION {json.dumps(release)}\n")
    options.write_text('#define JQ_CONFIG "DesktopOS; Oniguruma; decNumber"\n')
    text = (root / "src/main.c").read_text()
    upstream = 'jv_string("$ORIGIN/../lib/jq"),\n                                jv_string("$ORIGIN/../lib")'
    if text.count(upstream) != 1:
        raise RuntimeError("jq's default module search paths no longer match")
    main.write_text(text.replace(upstream, 'jv_string("/Desktop/Libraries/jq")'))
    # Meson outputs are flat; upstream includes its generated files as src/name.
    forwarders = builtin.parent / "src"
    forwarders.mkdir(exist_ok=True)
    for path in (builtin, version, options):
        (forwarders / path.name).write_text(f'#include "../{path.name}"\n')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--sources", action="store_true")
    parser.add_argument("--test-files", action="store_true")
    parser.add_argument("outputs", nargs="*", type=Path)
    args = parser.parse_args()
    if args.sources:
        paths = [*sources(args.source, "LIBJQ_SRC"), args.source / "src/lexer.c", args.source / "src/parser.c"]
        onig = args.source / "vendor/oniguruma"
        paths += sources(onig / "src", "libonig_la_SOURCES")
        for path in paths:
            if not path.is_file():
                raise RuntimeError(f"Missing {path}; initialize external/jq recursively")
        print("\n".join(str(path) for path in paths))
    elif args.test_files:
        paths = [
            args.source / "tests" / name
            for name in ("jq.test", "onig.test", "man.test", "manonig.test", "optional.test")
        ]
        paths += sorted(path for path in (args.source / "tests/modules").rglob("*") if path.is_file())
        print("\n".join(str(path) for path in paths))
    else:
        if len(args.outputs) != 4:
            parser.error("expected builtin.inc, version.h, config_opts.inc and desktop-main.c outputs")
        generate(args.source, args.outputs)


if __name__ == "__main__":
    main()
