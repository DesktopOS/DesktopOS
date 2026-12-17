#!/usr/bin/env python3
"""The SDK's compiler driver, installed as bin/desktop-cc and bin/desktop-c++.

Presents an ordinary cross compiler to a build system. It runs the recorded clang for the
DesktopOS target with the SDK as its sysroot, so clang finds the SDK's headers and links the
way the system's own programs and libraries are linked (toolchain/README.md#the-target).
Compiling (-c, -E, -S, -M, -MM, -fsyntax-only) adds the SDK's language flags before the
caller's, so the caller's own flags win. Anything else links: sources are compiled to
temporary objects first, then clang links them, as a program or, with -shared, a shared
library. Each image gets a .dbg companion, as in-tree images do.

DESKTOP_COMPILER_LAUNCHER, when the environment has it, is a command that runs the compiler it is
given, such as `ccache`, with any arguments of its own, and compiles run through it.

Every compile names the SDK's files /sdk/... and the toolchain's /toolchain/... in __FILE__ and
debug data, and when the environment names a DESKTOP_SOURCE_ROOT, that directory's files
relative to it, so an image names no directory of the machine that built it
(library/sdk.md#file-names).

Everything it needs is in share/desktop-sdk.json beside it; see library/sdk.md."""

from __future__ import annotations

import importlib.util
import json
import os
import shlex
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field

# Options whose value is the next argument, so that value is not mistaken for an input.
SEPARATE_VALUE = {
    "-o",
    "-x",
    "-D",
    "-U",
    "-I",
    "-L",
    "-l",
    "-u",
    "-e",
    "-T",
    "-MF",
    "-MT",
    "-MQ",
    "-include",
    "-imacros",
    "-isystem",
    "-iquote",
    "-idirafter",
    "-iprefix",
    "-iwithprefix",
    "-Xclang",
    "-Xlinker",
    "-Xassembler",
    "-Xpreprocessor",
    "-mllvm",
    "-arch",
    "-target",
    "--target",
    "-z",
}

SOURCE_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".c++", ".C", ".S", ".s", ".m", ".mm", ".i", ".ii")
COMPILE_ONLY = {"-c", "-E", "-S", "-M", "-MM", "-fsyntax-only"}
QUERIES = {"--version", "-v", "-dumpversion", "-dumpmachine", "-###"}


class Input(str):
    """A link item clang takes as it is: a file, or an -L or -l option. Every other link item is
    an argument for the linker itself, including a value that follows its option."""


@dataclass
class Invocation:
    """A command line, sorted into what each step needs."""

    compile_only: bool = False
    shared: bool = False
    output: str | None = None
    # Arguments for compiling, in order: every flag that is not an input or the linker's.
    compile_args: list[str] = field(default_factory=list)
    sources: list[str] = field(default_factory=list)
    # The linker's view, in command line order: objects, archives, shared objects, -L, -l and
    # translated linker flags. Sources appear as None until compiled.
    link_items: list[str | None] = field(default_factory=list)
    default_libraries: bool = True
    # -nostdlib, -nodefaultlibs and -nostartfiles, which clang's link applies.
    link_flags: list[str] = field(default_factory=list)
    query: bool = False
    linker_query: bool = False
    verbose: bool = False
    static: bool = False


def expand_response_files(args: list[str]) -> list[str]:
    """Replaces each @file with the arguments it holds, as clang does."""
    expanded = []
    for arg in args:
        if arg.startswith("@") and os.path.isfile(arg[1:]):
            with open(arg[1:], encoding="utf-8") as handle:
                expanded += expand_response_files(shlex.split(handle.read()))
        else:
            expanded.append(arg)
    return expanded


def is_source(path: str) -> bool:
    return path.endswith(SOURCE_SUFFIXES) or path == "-"


def parse(args: list[str]) -> Invocation:
    invocation = Invocation()
    index = 0
    while index < len(args):
        arg = args[index]
        value = None
        if arg in SEPARATE_VALUE and index + 1 < len(args):
            value = args[index + 1]
            index += 1
        index += 1

        if arg in COMPILE_ONLY:
            invocation.compile_only = True
            invocation.compile_args.append(arg)
        elif arg == "-o":
            invocation.output = value
        elif arg == "-shared":
            invocation.shared = True
        elif arg in ("-static", "-static-pie"):
            invocation.static = True
        elif arg in ("-nostdlib", "-nodefaultlibs"):
            invocation.default_libraries = False
            invocation.link_flags.append(arg)
        elif arg == "-nostartfiles":
            invocation.link_flags.append(arg)
        elif arg in ("-pie", "-no-pie", "-pthread", "-s", "-rdynamic"):
            if arg == "-rdynamic":
                invocation.link_items.append("--export-dynamic")
            elif arg == "-pthread":
                invocation.compile_args.append(arg)
        elif arg.startswith("-Wl,"):
            pieces = [piece for piece in arg[4:].split(",") if piece]
            if pieces in (["--version"], ["-v"]):
                invocation.linker_query = True
            invocation.link_items += pieces
        elif arg == "-Xlinker":
            invocation.link_items.append(value)
        elif arg in ("-L", "-l"):
            invocation.link_items.append(Input(arg + value))
        elif arg.startswith(("-L", "-l")) and len(arg) > 2:
            invocation.link_items.append(Input(arg))
        elif arg == "-u":
            invocation.link_items += ["--undefined", value]
        elif arg == "-e":
            invocation.link_items += ["--entry", value]
        elif arg == "-T":
            invocation.link_items += ["-T", value]
        elif arg == "-z":
            invocation.link_items += ["-z", value]
        elif arg in QUERIES or arg.startswith(("-print-", "--print-")):
            invocation.query = invocation.query or arg != "-v"
            invocation.verbose = invocation.verbose or arg == "-v"
            invocation.compile_args.append(arg)
        elif arg.startswith("-") and arg != "-":
            invocation.compile_args.append(arg)
            if value is not None:
                invocation.compile_args.append(value)
        elif is_source(arg):
            invocation.sources.append(arg)
            invocation.link_items.append(None)
        else:
            invocation.link_items.append(Input(arg))
    return invocation


class Sdk:
    def __init__(self, root: str):
        self.root = root
        with open(os.path.join(root, "share", "desktop-sdk.json"), encoding="utf-8") as handle:
            self.description = json.load(handle)

    def target_flags(self) -> list[str]:
        """The target and the SDK as its sysroot, which every compile and link starts with."""
        return ["--target=" + self.description["triple"], "--sysroot=" + self.root]

    def tool(self, name: str) -> str:
        return self.description["tools"][name]["path"]

    def check_tools(self) -> None:
        """Refuses to run when the compiler is no longer the one the SDK was exported with. The
        tree's objects are ThinLTO bitcode, so compiler and linker must be the same LLVM as the
        one that built them, and tools/toolchain.py rebuilds it at the same path."""
        stale = None
        for name in ("clang", "clang++"):
            tool = self.description["tools"][name]
            resolved = os.path.realpath(tool["path"])
            if resolved != tool["resolved"]:
                stale = f"{tool['path']} is now {resolved}, but this SDK was exported with {tool['resolved']}"
        stamp = os.path.join(
            os.path.dirname(os.path.dirname(self.description["tools"]["clang"]["resolved"])), "toolchain.json"
        )
        try:
            with open(stamp, encoding="utf-8") as handle:
                current = json.load(handle)
        except (OSError, ValueError):
            current = {}
        if stale is None and current != self.description.get("toolchain", {}):
            stale = f"the toolchain in {os.path.dirname(stamp)} was rebuilt since this SDK was exported"
        if stale:
            sys.stderr.write(
                f"desktop-cc: {stale}. Its libraries are bitcode for the LLVM it was exported with; "
                "rebuild the OS and run `ninja sdk` again.\n"
            )
            raise SystemExit(1)

    def path_flags(self) -> list[str]:
        """The file prefix maps library/sdk.md#file-names describes. Debug data names a file under the source
        root relative to it: the compile's directory is recorded relative to the root, and the root as seen from
        that directory. A compile run outside the root records its own directory as `.`, and the root as seen
        from there when it is below it; when it is elsewhere, the way there would name the machine's directories,
        and its files are named relative to it."""
        flags = ["-ffile-prefix-map=" + self.root + "/=/sdk/"]
        toolchains = set()
        for name in ("clang", "clang++"):
            tool = self.description["tools"][name]
            for path in (os.path.normpath(tool["path"]), tool["resolved"]):
                toolchains.add(os.path.dirname(os.path.dirname(path)))
        flags += ["-ffile-prefix-map=" + directory + "/=/toolchain/" for directory in sorted(toolchains)]

        source = os.environ.get("DESKTOP_SOURCE_ROOT")
        if source:
            here = os.getcwd()
            roots = sorted({os.path.abspath(source), os.path.realpath(source)})
            inside = [root for root in roots if os.path.commonpath([root, here]) == root]
            for root in roots:
                way = os.path.relpath(root, here)
                if root not in inside and way.startswith(os.pardir):
                    way = ""
                flags += [
                    "-fmacro-prefix-map=" + root + "/=",
                    "-fdebug-prefix-map=" + root + "/=" + (way + "/" if way else ""),
                ]
            flags.append("-fdebug-compilation-dir=" + (os.path.relpath(here, inside[0]) if inside else "."))
        return flags

    def compile_flags(self, language: str, user_args: list[str]) -> list[str]:
        flags = self.description["compile"]
        result = self.target_flags() + list(flags["common"]) + list(flags[language]) + self.path_flags()
        # Clang refuses whole-program vtables without LTO, so a caller turning LTO off drops it too.
        if "-fno-lto" in user_args:
            result = [flag for flag in result if flag != "-fwhole-program-vtables"]
        return result


def run(command: list[str], verbose: bool) -> None:
    if verbose:
        sys.stderr.write(" ".join(shlex.quote(part) for part in command) + "\n")
    result = subprocess.run(command)
    if result.returncode != 0:
        raise SystemExit(result.returncode)


def load_link_tool(sdk: Sdk):
    path = os.path.join(sdk.root, "share", "link-and-split.py")
    spec = importlib.util.spec_from_file_location("link_and_split", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def without_run_paths(items: list[str]) -> list[str]:
    """Drops -rpath, which build systems add for running from the build directory. The Loader
    finds libraries in the program's bundle and /Desktop/Libraries and reads no run path, so
    one would only carry a build machine's path into the image."""
    result = []
    skip = False
    for item in items:
        if skip:
            skip = False
        elif item in ("-rpath", "--rpath"):
            skip = True
        elif not item.startswith(("-rpath=", "--rpath=")):
            result.append(item)
    return result


def has_soname(items: list[str]) -> bool:
    return any(item in ("-soname", "--soname", "-h") or item.startswith(("-soname=", "--soname=")) for item in items)


def linker_arguments(items: list[str]) -> list[str]:
    """The caller's link items as clang arguments: inputs as they are, and everything else
    through -Xlinker, which keeps a value containing a comma whole."""
    result = []
    for item in items:
        if isinstance(item, Input):
            result.append(item)
        else:
            result += ["-Xlinker", item]
    return result


def link(sdk: Sdk, invocation: Invocation, language: str) -> None:
    if invocation.static:
        sys.stderr.write("desktop-cc: static programs are not supported; programs link the base libraries.\n")
        raise SystemExit(1)

    output = invocation.output or "a.out"
    with tempfile.TemporaryDirectory(prefix="desktop-cc-") as scratch:
        objects = []
        compiler = sdk.tool("clang++" if language == "c++" else "clang")
        for position, source in enumerate(invocation.sources):
            obj = os.path.join(scratch, f"{position}-{os.path.basename(source)}.o")
            flags = sdk.compile_flags(language, invocation.compile_args)
            # A shared library's own sources are position-independent; the caller may still say so.
            if invocation.shared:
                flags.append("-fPIC")
            run([compiler, *flags, *invocation.compile_args, "-c", source, "-o", obj], invocation.verbose)
            objects.append(obj)

        style = "shared" if invocation.shared else "program"
        inputs = []
        compiled = iter(objects)
        for item in invocation.link_items:
            inputs.append(Input(next(compiled)) if item is None else item)
        inputs = without_run_paths(inputs)

        # The driver adds the start files, base libraries and compiler-rt, and the link options
        # every image has; the SDK adds only what the tree's own links add beyond those.
        arguments = sdk.target_flags() + list(sdk.description["link"][style]) + invocation.link_flags
        if invocation.shared:
            arguments.append("-shared")
            if not has_soname(inputs):
                arguments += ["-Xlinker", "-soname", "-Xlinker", os.path.basename(output)]
        arguments += linker_arguments(inputs)

        link_tool = load_link_tool(sdk)
        if invocation.verbose:
            arguments.append("-v")
            sys.stderr.write(" ".join(shlex.quote(part) for part in [compiler, *arguments]) + "\n")
        # A port's functions keep no names in its image: Chromium's would add hundreds of
        # megabytes. Its crashes are named by its exported symbols; see
        # services/crashreporter.md#naming-frames.
        link_tool.link_and_split(
            compiler,
            sdk.tool("objcopy"),
            output,
            output + ".dbg",
            style,
            arguments,
            driver=True,
            function_symbols=False,
        )


def main(argv: list[str]) -> int:
    name = os.path.basename(argv[0])
    language = "c++" if name.endswith(("c++", "++")) else "c"
    root = os.path.dirname(os.path.dirname(os.path.realpath(argv[0])))
    sdk = Sdk(root)
    sdk.check_tools()

    args = expand_response_files(argv[1:])
    invocation = parse(args)

    inputs = [item for item in invocation.link_items if item is None or not item.startswith("-")]
    if invocation.linker_query and not inputs:
        return subprocess.run([sdk.tool("ld"), "--version"]).returncode

    compiler = sdk.tool("clang++" if language == "c++" else "clang")
    if invocation.compile_only or invocation.query or not inputs:
        command = [compiler, *sdk.compile_flags(language, args), *args]
        if invocation.verbose and invocation.query:
            sys.stderr.write(" ".join(shlex.quote(part) for part in command) + "\n")
        if invocation.compile_only:
            command = shlex.split(os.environ.get("DESKTOP_COMPILER_LAUNCHER", "")) + command
        return subprocess.run(command).returncode

    link(sdk, invocation, language)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
