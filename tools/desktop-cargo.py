#!/usr/bin/env python3
"""The SDK's cargo, installed as bin/desktop-cargo.

Runs the cargo the OS was built with, and its rustc, for the SDK's target, so a Rust package
builds for DesktopOS with `desktop-cargo build`. It sets, from where the SDK is found, so the SDK
can be moved:

- the target, the SDK's triple, as the default for `build`, `run`, `test` and the rest;
- the rustc beside the cargo, whose standard library for the target the toolchain built;
- the SDK's desktop-cc as the linker, and desktop-cc, desktop-c++ and ar as the C compiler,
  C++ compiler and archiver of crates that build C (the cc crate's CC_<target> and the rest);
- the libc crate as share/rust/libc, the copy with DesktopOS's module, in place of crates.io's,
  as a [patch]. A lock file that already names an earlier libc keeps it until
  `desktop-cargo update -p libc` moves it to the patch. Cargo applies no [patch] to vendored
  crates, so a vendored build replaces the vendored libc with the SDK's copy instead, and sets
  DESKTOP_CARGO_VENDORED_LIBC to leave the patch out;
- path remapping, so file!(), panics and debug data name the SDK's files /sdk/..., cargo's home
  /cargo/..., the standard library's source in the toolchain's sysroot /rustc/<commit>/..., as
  the prebuilt standard library names it, and when the environment names a DESKTOP_SOURCE_ROOT,
  that directory's files relative to it, as desktop-cc does for C (library/sdk.md#file-names).

All but the patch and the remapping are environment variables (CARGO_BUILD_TARGET, RUSTC, the
linker's and the cc crate's), which cargo merges with its configuration files and command line,
so the caller's `--config` and `--target` still apply. The patch can only be cargo configuration
on the command line, and `--config` given after the subcommand replaces any given before it, so
the patch and any `--config` the caller put before the subcommand are passed after it. The
remapping is added to the caller's RUSTFLAGS or CARGO_ENCODED_RUSTFLAGS when one is set, which
cargo takes in place of any configured rustflags, and is otherwise the target's rustflags in
configuration, which cargo merges with the target's rustflags in configuration files but takes
in place of their build.rustflags.
It refuses to run when Rust has been rebuilt since the SDK was exported, as desktop-cc does
for the C toolchain. See library/sdk.md."""

from __future__ import annotations

import json
import os
import subprocess
import sys


def main(argv: list[str]) -> int:
    root = os.path.dirname(os.path.dirname(os.path.realpath(argv[0])))
    with open(os.path.join(root, "share", "desktop-sdk.json"), encoding="utf-8") as handle:
        description = json.load(handle)

    rust = description.get("rust")
    if not rust:
        sys.stderr.write("desktop-cargo: this SDK was exported without Rust.\n")
        return 1
    try:
        with open(rust["stamp"], encoding="utf-8") as handle:
            current = json.load(handle)
    except (OSError, ValueError):
        current = None
    if current != rust["identity"]:
        sys.stderr.write(
            f"desktop-cargo: Rust in {os.path.dirname(rust['stamp'])} was rebuilt since this SDK was exported. "
            "Its libc crate and standard library go together; rebuild the OS and run `ninja sdk` again.\n"
        )
        return 1

    triple = description["triple"]
    target = triple.replace("-", "_")
    bin_directory = os.path.join(root, "bin")
    environment = dict(
        os.environ,
        CARGO_BUILD_TARGET=os.environ.get("CARGO_BUILD_TARGET", triple),
        RUSTC=rust["rustc"],
        **{
            f"CARGO_TARGET_{target.upper()}_LINKER": os.path.join(bin_directory, "desktop-cc"),
            f"CC_{target}": os.path.join(bin_directory, "desktop-cc"),
            f"CXX_{target}": os.path.join(bin_directory, "desktop-c++"),
            f"AR_{target}": os.path.join(bin_directory, "ar"),
        },
    )

    configuration = []
    remapping = remap_flags(root, rust["source"])
    if "CARGO_ENCODED_RUSTFLAGS" in os.environ:
        encoded = os.environ["CARGO_ENCODED_RUSTFLAGS"]
        environment["CARGO_ENCODED_RUSTFLAGS"] = "\x1f".join(([encoded] if encoded else []) + remapping)
    elif "RUSTFLAGS" in os.environ:
        # RUSTFLAGS is split at spaces, which a path may hold, so the two are passed encoded.
        environment.pop("RUSTFLAGS")
        environment["CARGO_ENCODED_RUSTFLAGS"] = "\x1f".join(os.environ["RUSTFLAGS"].split() + remapping)
    else:
        configuration += ["--config", f"target.{triple}.rustflags = {json.dumps(remapping)}"]
    if not os.environ.get("DESKTOP_CARGO_VENDORED_LIBC"):
        libc = os.path.join(root, "share", "rust", "libc")
        configuration += ["--config", f"patch.crates-io.libc.path = {json.dumps(libc)}"]
    return subprocess.run([rust["cargo"], *with_configuration(argv[1:], configuration)], env=environment).returncode


def remap_flags(sdk: str, standard: dict[str, str]) -> list[str]:
    """rustc's --remap-path-prefix for the SDK, cargo's home, the standard library's source and the source root.
    rustc applies the last that matches, so the more specific come last.

    rustc names the prebuilt standard library's files /rustc/<commit>/..., but while the sysroot holds their
    source, it names them by their path there in code it compiles from the standard library's generic and inline
    functions, such as their panic locations, unless a --remap-path-prefix maps that path."""
    home = os.environ.get("CARGO_HOME") or os.path.join(os.path.expanduser("~"), ".cargo")
    maps = [(os.path.realpath(home), "/cargo"), (sdk, "/sdk"), (standard["path"], standard["name"])]
    source = os.environ.get("DESKTOP_SOURCE_ROOT")
    if source:
        maps += [(root, "") for root in sorted({os.path.abspath(source), os.path.realpath(source)})]
    maps.sort(key=lambda item: len(item[0]))
    return [f"--remap-path-prefix={path}={replacement}" for path, replacement in maps]


# Cargo's options before a subcommand that take the next argument as their value.
VALUE_OPTIONS = {"--config", "-Z", "-C", "--color", "--explain"}


def with_configuration(arguments: list[str], configuration: list[str]) -> list[str]:
    """`arguments` with `configuration` placed after the subcommand, and any --config before the
    subcommand moved after it too, since cargo keeps only the last place --config appears."""
    before, moved = [], []
    index = 0
    while index < len(arguments):
        argument = arguments[index]
        if argument == "--config" and index + 1 < len(arguments):
            moved += arguments[index : index + 2]
            index += 2
        elif argument.startswith("--config="):
            moved.append(argument)
            index += 1
        elif argument in VALUE_OPTIONS and index + 1 < len(arguments):
            before += arguments[index : index + 2]
            index += 2
        elif argument.startswith("-"):
            before.append(argument)
            index += 1
        else:
            # The subcommand.
            return [*before, argument, *configuration, *moved, *arguments[index + 1 :]]
    # No subcommand, such as --version: nothing builds, so nothing needs patching.
    return [*before, *moved]


if __name__ == "__main__":
    sys.exit(main(sys.argv))
