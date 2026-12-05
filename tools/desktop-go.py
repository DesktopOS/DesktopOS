#!/usr/bin/env python3
"""The SDK's go command, installed as bin/desktop-go.

Runs the go command the toolchain built, which knows the desktopos GOOS, for the SDK's architecture, so a Go
package builds for DesktopOS with `desktop-go build`. It sets, from where the SDK is found, so the SDK can be moved:

- GOOS=desktopos and GOARCH for the SDK's architecture, with GOAMD64=v3, the system's own baseline, unless the caller
  chose a level;
- the SDK's desktop-cc and desktop-c++ as CC and CXX: every program is linked by desktop-cc, since it links the C
  library's startup archive, and cgo compiles with them;
- desktop-pkg-config as PKG_CONFIG, for cgo packages that name one;
- GOTOOLCHAIN=local, so a go.mod naming a newer Go fails rather than downloading a toolchain that has no DesktopOS;
- CGO_ENABLED=1 unless the caller set it, as go defaults it where it finds a C compiler, though not when building for
  another system.

These are environment variables, so the caller's own Go configuration still applies to everything else.

It refuses to run when Go has been rebuilt since the SDK was exported, as desktop-cargo does for Rust. Working on the
port itself, DESKTOP_GO_ROOT names a Go tree to use in place of the installed one, such as build/toolchain/go-src
after make.bash, and the check is skipped. See library/sdk.md#go."""

from __future__ import annotations

import json
import os
import sys

GOARCH = {"aarch64": "arm64", "x86_64": "amd64"}


def main(argv: list[str]) -> int:
    root = os.path.dirname(os.path.dirname(os.path.realpath(argv[0])))
    with open(os.path.join(root, "share", "desktop-sdk.json"), encoding="utf-8") as handle:
        description = json.load(handle)

    go = description.get("go")
    if not go:
        sys.stderr.write("desktop-go: this SDK was exported without Go.\n")
        return 1

    goroot = os.environ.get("DESKTOP_GO_ROOT")
    if not goroot:
        goroot = go["root"]
        try:
            with open(go["stamp"], encoding="utf-8") as handle:
                current = json.load(handle)
        except (OSError, ValueError):
            current = None
        if current != go["identity"]:
            sys.stderr.write(
                f"desktop-go: Go in {goroot} was rebuilt since this SDK was exported; run `ninja sdk` again.\n"
            )
            return 1

    bin_directory = os.path.join(root, "bin")
    environment = dict(
        os.environ,
        GOOS="desktopos",
        GOARCH=GOARCH[description["architecture"]],
        CC=os.path.join(bin_directory, "desktop-cc"),
        CXX=os.path.join(bin_directory, "desktop-c++"),
        PKG_CONFIG=os.path.join(bin_directory, "desktop-pkg-config"),
        GOTOOLCHAIN="local",
    )
    environment.pop("GOROOT", None)
    environment.setdefault("GOAMD64", "v3")
    environment.setdefault("CGO_ENABLED", "1")

    program = os.path.join(goroot, "bin", "go")
    os.execve(program, [program, *argv[1:]], environment)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
