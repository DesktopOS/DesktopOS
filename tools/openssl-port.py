#!/usr/bin/env python3
"""Configure OpenSSL for DesktopOS on the build machine and describe its build to Meson.

OpenSSL's own build is Configure (Perl) writing a Makefile. Configure runs here, out of tree, for
the target's Linux configuration with the options below; the generated headers, the assembly the
perlasm scripts write and the few generated C files come from that Makefile. Meson then compiles
every object itself, with the include directories and definitions the Makefile's rule for that
object names, grouped so objects sharing flags share an archive.

    openssl-port.py prepare SOURCE OUTPUT ARCH CC   configure and generate, once per input change
    openssl-port.py groups OUTPUT TARGET            the group numbers making up TARGET
    openssl-port.py flags OUTPUT GROUP              that group's compiler flags, one per line
    openssl-port.py sources OUTPUT GROUP            that group's upstream sources, one per line
    openssl-port.py generated OUTPUT GROUP          the names of its generated sources
    openssl-port.py copy OUTPUT GROUP DIRECTORY     copies its generated sources there, for Meson
    openssl-port.py headers SOURCE OUTPUT           the public headers, as NAME=PATH lines
    openssl-port.py version SOURCE                  the release, such as 4.1.0

TARGET is libcrypto, libssl or openssl (the command-line program). See ports/openssl/README.md.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

# Where the installed configuration and trust store live; see ports/openssl/README.md.
OPENSSLDIR = "/Desktop/Data/ssl"

# Shared libraries with the providers built in (no-module), without the parts this system cannot back: loadable
# modules, the Linux kernel's TLS offload, ucontext-based async jobs and the mlock-based secure heap. QUIC is left
# out until something needs it. Seeding is getentropy, which the C library answers from the kernel's generator.
# OpenSSL 4 has no engines, so there are none to leave out.
OPTIONS = [
    "no-module",
    "no-dso",
    "no-async",
    "no-secure-memory",
    "no-ktls",
    "no-quic",
    "no-tests",
    "no-docs",
    "no-uplink",
    "--with-rand-seed=getrandom",
    "--openssldir=" + OPENSSLDIR,
]

TARGETS = {"aarch64": "linux-aarch64", "x86_64": "linux-x86_64"}

# Flags for single files, beyond what the Makefile names. armcap.c reads aarch64's instruction set
# extensions with getauxval only where it recognizes the C library; otherwise it executes each
# candidate instruction under a SIGILL handler, and nothing here delivers SIGILL.
EXTRA_FLAGS = {
    "crypto/armcap.c": ["-DOSSL_IMPLEMENT_GETAUXVAL", "-include", "sys/auxv.h"],
}


# Bumped when the description written below changes shape, so an old one is regenerated.
FORMAT = 3


def release(source: Path) -> dict[str, str]:
    """VERSION.dat's fields."""
    return dict(line.split("=", 1) for line in (source / "VERSION.dat").read_text().splitlines() if "=" in line)


def version(source: Path) -> str:
    fields = release(source)
    return f"{fields['MAJOR']}.{fields['MINOR']}.{fields['PATCH']}"


def product_targets(source: Path) -> dict[str, list[str]]:
    """The Makefile targets for each thing Meson builds, whose objects make it up. The shared
    libraries are named for the release's SHLIB_VERSION, as libcrypto.so.4."""
    shared = release(source)["SHLIB_VERSION"]
    return {
        "libcrypto": [f"libcrypto.so.{shared}"],
        "libssl": [f"libssl.so.{shared}"],
        "openssl": ["apps/openssl"],
    }


def run(command: list[str], cwd: Path, env: dict[str, str] | None = None) -> None:
    result = subprocess.run(command, cwd=cwd, env=env, capture_output=True, text=True)
    if result.returncode:
        sys.stderr.write(result.stdout + result.stderr)
        raise SystemExit(f"openssl-port: {' '.join(command[:3])} failed")


def makefile_rules(text: str) -> tuple[dict[str, list[str]], dict[str, str]]:
    """Each target's prerequisites, and each target's first recipe line."""
    text = text.replace("\\\n", " ")
    prerequisites: dict[str, list[str]] = {}
    recipes: dict[str, str] = {}
    current = None
    for line in text.split("\n"):
        if line.startswith("\t"):
            if current and current not in recipes:
                recipes[current] = line[1:]
            continue
        current = None
        match = re.match(r"^([^\s:=#][^:=]*?):(?!=)\s*(.*)$", line)
        if match and " " not in match[1]:
            current = match[1]
            prerequisites[current] = match[2].split()
    return prerequisites, recipes


def variables(text: str) -> dict[str, str]:
    values = {}
    for match in re.finditer(r"^([A-Za-z_][A-Za-z0-9_]*)=(.*)$", text.replace("\\\n", " "), re.MULTILINE):
        values.setdefault(match[1], match[2].strip())
    return values


def expand(value: str, values: dict[str, str]) -> str:
    for _ in range(8):
        expanded = re.sub(r"\$\(([A-Za-z_][A-Za-z0-9_]*)\)", lambda m: values.get(m[1], ""), value)
        if expanded == value:
            break
        value = expanded
    return value


def objects(target: str, prerequisites: dict[str, list[str]], seen: set[str]) -> list[str]:
    """The objects that make up a library or program, following the archives it is made of."""
    found = []
    for item in prerequisites.get(target, []):
        if item.endswith(".o"):
            found.append(item)
        elif item.endswith(".a") and item not in seen and item not in ("libcrypto.a", "libssl.a"):
            seen.add(item)
            found += objects(item, prerequisites, seen)
    return found


def describe(source_root: Path, output: Path) -> dict:
    text = (output / "Makefile").read_text()
    prerequisites, recipes = makefile_rules(text)
    values = variables(text)

    groups: list[dict] = []
    keyed: dict[tuple, int] = {}
    products: dict[str, list[int]] = {}
    generated: set[str] = set()
    for product, targets in product_targets(source_root).items():
        members: list[int] = []
        for target in targets:
            for item in objects(target, prerequisites, set()):
                source = prerequisites[item][0]
                recipe = recipes[item]
                # Everything between the compiler and the output that names a directory or a
                # definition. $(LIB_CPPFLAGS) and friends are expanded from the Makefile's values;
                # its CFLAGS (optimization, -fPIC, -pthread) are the target build's to choose.
                words = shlex.split(expand(recipe.split(" -MMD ")[0].split(" -c ")[0], values))
                flags = []
                for word in words:
                    if word.startswith("-I"):
                        directory = word[2:]
                        if not os.path.isabs(directory):
                            directory = str(output / directory)
                        flags.append("-I" + os.path.normpath(directory))
                    elif word.startswith("-D"):
                        flags.append(word)
                path = os.path.normpath(output / source)
                # A generated source is compiled from a copy beside its archive (see `copy`), so the
                # directory it was generated in, where its quoted includes look first, joins its
                # include path: crypto/ssl_err.c includes the crypto/sslerr.h generated beside it.
                if not path.startswith(str(source_root) + os.sep):
                    flags.append("-I" + os.path.dirname(path))
                # The source and any headers the rule names that Configure's Makefile generates,
                # rather than finds in the source tree.
                for prerequisite in prerequisites[item]:
                    if not os.path.normpath(output / prerequisite).startswith(str(source_root) + os.sep):
                        generated.add(prerequisite)
                relative = os.path.relpath(path, source_root)
                flags += EXTRA_FLAGS.get(relative, [])
                key = tuple(flags)
                if key not in keyed:
                    keyed[key] = len(groups)
                    groups.append({"flags": flags, "sources": [], "generated": []})
                if source in generated:
                    groups[keyed[key]]["generated"].append(source)
                else:
                    groups[keyed[key]]["sources"].append(path)
                if keyed[key] not in members:
                    members.append(keyed[key])
        products[product] = members
    return {"format": FORMAT, "groups": groups, "products": products, "generated": sorted(generated)}


def prepare(source: Path, output: Path, arch: str, compiler: str) -> None:
    arguments = [TARGETS[arch], *OPTIONS]
    fingerprint = hashlib.sha256(
        json.dumps(
            [
                FORMAT,
                arguments,
                compiler,
                (source / "VERSION.dat").read_text(),
                Path(__file__).read_text(),
                subprocess.run(["git", "-C", str(source), "rev-parse", "HEAD"], capture_output=True, text=True).stdout,
            ]
        ).encode()
    ).hexdigest()
    stamp = output / "port.stamp"
    if stamp.exists() and stamp.read_text() == fingerprint and (output / "port.json").exists():
        return

    output.mkdir(parents=True, exist_ok=True)
    stamp.unlink(missing_ok=True)
    # The compiler is named for the perlasm scripts, which ask its assembler which instructions
    # it accepts; nothing is compiled here. It is found on the path so that the line buildinf.h
    # keeps for `openssl version -f` names it without the build machine's directories, and the
    # build date is fixed, so that buildinf.h is reproducible.
    environment = dict(
        os.environ,
        CC=os.path.basename(compiler),
        PATH=os.pathsep.join([os.path.dirname(os.path.abspath(compiler)), os.environ.get("PATH", "")]),
        SOURCE_DATE_EPOCH="0",
    )
    run(["perl", str(source / "Configure"), *arguments], output, environment)
    description = describe(source, output)
    # With the version scripts that limit each library's exports to its public API, from upstream's
    # ordinals without the symbols of features configured out. Each is made afresh: the Makefile's
    # rules name the scripts that write them, not the configuration, so a file such as buildinf.h,
    # which quotes the compiler, would otherwise outlive a change to it.
    products = ["libcrypto.ld", "libssl.ld", *description["generated"]]
    for name in products:
        (output / name).unlink(missing_ok=True)
    run(["make", "build_generated", *products], output, environment)

    (output / "port.json").write_text(json.dumps(description, indent=1))
    stamp.write_text(fingerprint)


def main() -> None:
    command, *arguments = sys.argv[1:] or ["help"]
    if command == "prepare" and len(arguments) == 4:
        prepare(Path(arguments[0]).resolve(), Path(arguments[1]).resolve(), arguments[2], arguments[3])
        return

    if command == "copy" and len(arguments) == 3:
        output = Path(arguments[0])
        description = json.loads((output / "port.json").read_text())
        for name in description["groups"][int(arguments[1])]["generated"]:
            shutil.copyfile(output / name, Path(arguments[2]) / Path(name).name)
        return

    if command == "version" and len(arguments) == 1:
        print(version(Path(arguments[0])))
        return

    if command == "headers" and len(arguments) == 2:
        # The public headers as the SDK installs them: upstream's, and those Configure generated
        # from the templates beside them, which take their place.
        public = {}
        for root in (Path(arguments[0]) / "include/openssl", Path(arguments[1]) / "include/openssl"):
            for header in sorted(root.glob("*.h")):
                public["openssl/" + header.name] = str(header)
        print("\n".join(f"{name}={path}" for name, path in sorted(public.items())))
        return

    if command == "generated" and len(arguments) == 2:
        description = json.loads((Path(arguments[0]) / "port.json").read_text())
        print("\n".join(Path(name).name for name in description["groups"][int(arguments[1])]["generated"]))
        return

    if command in ("groups", "flags", "sources") and len(arguments) == 2:
        description = json.loads((Path(arguments[0]) / "port.json").read_text())
        if command == "groups":
            print("\n".join(str(group) for group in description["products"][arguments[1]]))
        else:
            print("\n".join(description["groups"][int(arguments[1])][command]))
        return

    raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
