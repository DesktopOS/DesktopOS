#!/usr/bin/env python3
"""Resolve curl's upstream source lists and generate the files its tool build would.

    curl-port.py SOURCE --sources lib       libcurl's C files, one per line
    curl-port.py SOURCE --sources tool      the curl tool's, including the curlx files it compiles itself
    curl-port.py SOURCE --headers           the public headers, as curl/NAME=PATH lines
    curl-port.py SOURCE --version           the release, such as 8.22.0
    curl-port.py SOURCE OUTPUT...           write tool_hugehelp.c, tool_ca_embed.c, and netrc.c with
                                            its lookup renamed for ports/curl/netrc-agent.c to wrap

The lists come from lib/Makefile.inc and src/Makefile.inc, which upstream's autotools and CMake
builds both read. libcurl's leaves out what is written here. See ports/curl/README.md.
"""

from __future__ import annotations

import argparse
import re
from pathlib import Path


def variables(path: Path) -> dict[str, list[str]]:
    text = path.read_text().replace("\\\n", " ")
    found: dict[str, list[str]] = {}
    for match in re.finditer(r"^([A-Z_]+)\s*=\s*(.*)$", text, re.MULTILINE):
        words: list[str] = []
        for word in match[2].split():
            reference = re.fullmatch(r"\$\(([A-Z_]+)\)", word)
            words += found.get(reference[1], []) if reference else [word]
        found[match[1]] = words
    return found


# libcurl's files written by this script rather than compiled from upstream.
REWRITTEN = {"netrc.c"}

# Upstream's netrc lookup, renamed so that ports/curl/netrc-agent.c defines Curl_netrc_scan and can
# fall back to the key agent's passwords. Declared first, since the header names only the original.
NETRC_ENTRY = "NETRCcode Curl_netrc_scan(struct Curl_easy *data,"
NETRC_RENAMED = (
    "NETRCcode curl_port_netrc_scan(struct Curl_easy *data, struct store_netrc *store,\n"
    "                               const char *hostname, const char *user,\n"
    "                               const char *netrcfile, struct Curl_creds **pcreds);\n"
    "NETRCcode curl_port_netrc_scan(struct Curl_easy *data,"
)


def sources(root: Path, part: str) -> list[Path]:
    if part == "lib":
        names = [name for name in variables(root / "lib/Makefile.inc")["CSOURCES"] if name not in REWRITTEN]
        base = root / "lib"
    else:
        tool = variables(root / "src/Makefile.inc")
        names = tool["CURL_CFILES"] + tool["CURLX_CFILES"]
        base = root / "src"
    paths = [(base / name).resolve() for name in names if name.endswith(".c")]
    for path in paths:
        if not path.is_file():
            raise SystemExit(f"curl-port: {path} is missing; initialize external/curl")
    return paths


def generate(root: Path, outputs: list[Path]) -> None:
    hugehelp, ca_embed, netrc = outputs
    # What upstream writes when the built-in manual is disabled, and when no CA bundle is embedded.
    hugehelp.write_text('#include "tool_hugehelp.h"\n')
    ca_embed.write_text("extern const void *curl_ca_embed;\nconst void *curl_ca_embed;\n")
    text = (root / "lib/netrc.c").read_text()
    if text.count(NETRC_ENTRY) != 1:
        raise SystemExit("curl-port: lib/netrc.c no longer defines Curl_netrc_scan as expected")
    netrc.write_text(text.replace(NETRC_ENTRY, NETRC_RENAMED))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("--sources", choices=("lib", "tool"))
    parser.add_argument("--headers", action="store_true")
    parser.add_argument("--version", action="store_true")
    parser.add_argument("outputs", nargs="*", type=Path)
    arguments = parser.parse_args()
    if arguments.headers:
        headers = sorted((arguments.source / "include/curl").glob("*.h"))
        print("\n".join(f"curl/{header.name}={header.resolve()}" for header in headers))
    elif arguments.version:
        text = (arguments.source / "include/curl/curlver.h").read_text()
        # A git checkout says 8.22.0-DEV; upstream's release script removes the suffix from tarballs.
        print(re.search(r'#define LIBCURL_VERSION "([^"]+)"', text)[1].removesuffix("-DEV"))
    elif arguments.sources:
        print("\n".join(str(path) for path in sources(arguments.source, arguments.sources)))
    elif len(arguments.outputs) == 3:
        generate(arguments.source, arguments.outputs)
    else:
        parser.error("expected --sources or the three outputs")


if __name__ == "__main__":
    main()
