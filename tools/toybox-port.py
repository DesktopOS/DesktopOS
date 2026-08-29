#!/usr/bin/env python3
"""Generate toybox's build headers, its source list, and the shell aliases that reach it.

Upstream builds these with scripts/make.sh, which cannot be used here: it probes the host for
libraries by *linking* against them, which this tree can never do, and its sed pipelines need GNU
sed -- scripts/portability.sh looks for `gsed` and a Homebrew host need not have one. So the sed
is reimplemented below, where it is deterministic Python rather than dialect-dependent shell.

The two genuinely hard parts are *not* reimplemented. scripts/kconfig.c resolves `depends on` and
`default` across the whole symbol graph, and scripts/mkflags.c turns an option string into the
FLAG_x bit assignments the commands index by. Both are self-contained C files that compile on the
build machine with no configuration, so they are built and run rather than transcribed -- the same
reasoning tools/mlibc-sources.py gives for parsing upstream's own file lists instead of copying
them. A submodule bump then carries its own semantics forward instead of drifting from a copy.

Sources are read as latin-1 rather than UTF-8. Several toybox files are not valid UTF-8 (author
names in Latin-1), and every transformation here slices lines and writes them back, so a
byte-transparent codec round-trips them exactly where a strict one fails.

Two modes:

    --sources   print the .c files to compile, one per line, for meson's run_command at
                configure time. The set depends on the resolved config, so it cannot be a
                literal list.
    (default)   write the generated headers named on the command line.
"""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import subprocess
import tempfile

# What comes out of a generation run, flat. Meson forbids a path separator in a custom_target
# output name, but toys.h and eleven command sources include these as "generated/<name>.h" -- so
# the real files are flat and a generated/ directory of one-line forwarders sits beside them. See
# write_outputs().
HEADERS = ("config", "newtoys", "flags", "globals", "tags", "help")

# zsh has these as builtins. A function of the same name would replace the shell's own, which is a
# change to the shell rather than an addition to it, so the alias file leaves them alone.
ZSH_BUILTINS = frozenset(
    {
        "echo",
        "printf",
        "test",
        "true",
        "false",
        "pwd",
        "which",
        "kill",
        "time",
        "umask",
        "read",
        "cd",
        "let",
        "jobs",
        "type",
        "hash",
    }
)


def read(path: pathlib.Path) -> str:
    return path.read_text(encoding="latin-1")


def write(path: pathlib.Path, text: str) -> None:
    path.write_text(text, encoding="latin-1")


def run(command: list[str], stdin: str = "", **kwargs) -> str:
    """Latin-1 in and out, for the same reason read() and write() are: help text lifted out of the
    sources is not valid UTF-8, and a strict codec turns that into a build failure."""
    completed = subprocess.run(command, input=stdin.encode("latin-1"), check=True, capture_output=True, **kwargs)
    return completed.stdout.decode("latin-1")


def build_tool(source_root: pathlib.Path, work: pathlib.Path, host_cc: str, name: str) -> pathlib.Path:
    """Compile one of upstream's self-contained host helpers."""
    binary = work / name
    subprocess.run(
        [host_cc, "-O1", "-o", str(binary), str(source_root / "scripts" / f"{name}.c")],
        check=True,
    )
    return binary


def config_in(source_root: pathlib.Path) -> str:
    """generated/Config.in, which is scripts/genconfig.sh's genconfig() function.

    The IS_ANDROID and IS_FDPIC symbols are compiler builtins upstream probes for. Neither target
    defines them, so they are written out false rather than probed.
    """
    lines = [f"config IS_{name}\n\tbool\n\tdefault n\n" for name in ("ANDROID", "FDPIC")]

    toys = source_root / "toys"
    # Reverse sorted so that posix comes first and example last, as upstream's `sort -s -r` does.
    for group in sorted((p.name for p in toys.iterdir() if (p / "README").exists()), reverse=True):
        directory = toys / group
        if len(list(directory.iterdir())) < 2:
            continue

        title = read(directory / "README").splitlines()[0]
        lines.append(f'menu "{title}"\n')
        for command in sorted(p for p in directory.iterdir() if p.suffix == ".c"):
            lines.append(f"# toys/{group}/{command.name}")
            body: list[str] = []
            for line in read(command).splitlines():
                if line.startswith("*/"):
                    break
                if body or re.match(r"^config [A-Z]", line):
                    body.append(line)
            lines.extend(body)
            lines.append("")
        lines.append("endmenu")

    return "\n".join(lines) + "\n"


def resolve_config(source_root: pathlib.Path, port_root: pathlib.Path, work: pathlib.Path, host_cc: str) -> str:
    """Expand ports/toybox/miniconfig into a full .config, as `make macos_defconfig` does.

    Every symbol has to appear: config.h defines USE_x for each line of this file, and newtoys.h
    names USE_x for every command in the tree whether or not it is built. A symbol missing here is
    a use of an undefined function-like macro several hundred lines into a preprocessor pass.
    """
    write(work / "Config.in", read(source_root / "Config.in"))
    (work / "generated").mkdir(exist_ok=True)
    write(work / "generated" / "Config.in", config_in(source_root))

    miniconfig = port_root / "miniconfig"
    wanted = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", read(miniconfig), re.MULTILINE))

    kconfig = build_tool(source_root, work, host_cc, "kconfig")
    resolved = run([str(kconfig), "-n"], cwd=work, env={**os.environ, "KCONFIG_ALLCONFIG": str(miniconfig)})

    # A symbol that does not exist, or that `depends on` something switched off, is silently
    # dropped by kconfig -- and shows up much later as a command that is simply not in the binary.
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    if missing := sorted(wanted - enabled):
        raise SystemExit(
            f"{miniconfig}: these symbols did not survive kconfig: {' '.join(missing)}\n"
            "Either they do not exist or something they depend on is off."
        )

    return resolved


def config_header(resolved: str) -> str:
    """.config to CFG_x/USE_x/SKIP_x, which is the sed at the top of make.sh."""
    out = []
    for line in resolved.splitlines():
        if match := re.match(r"^# CONFIG_(.*) is not set", line):
            name = match[1]
            out.append(f"#define CFG_{name} 0\n#define USE_{name}(...)\n#define SKIP_{name}(...) __VA_ARGS__")
        elif match := re.match(r"^CONFIG_(.*)=y", line):
            name = match[1]
            out.append(f"#define CFG_{name} 1\n#define USE_{name}(...) __VA_ARGS__\n#define SKIP_{name}(...)")
        elif match := re.match(r"^CONFIG_(.*)=(.*)", line):
            out.append(f"#define CFG_{match[1]} {match[2]}")
    return "\n".join(out) + "\n"


def toy_sources(source_root: pathlib.Path) -> list[pathlib.Path]:
    return sorted((source_root / "toys").glob("*/*.c"))


def newtoys_header(source_root: pathlib.Path) -> str:
    """One USE_x(NEWTOY(...)) per command, multiplexer first and the rest sorted by name.

    The sort is what lets toy_find() binary search the table, so it is load bearing rather than
    tidy.
    """
    rows = []
    for path in toy_sources(source_root):
        for line in read(path).splitlines():
            if match := re.match(r"^(USE_[^(]*\(.*TOY\()([^,]*)(,.*)", line):
                rows.append((match[2], match[1] + match[2] + match[3]))
    rows.sort(key=lambda row: row[0])

    return "USE_TOYBOX(NEWTOY(toybox, 0, TOYFLAG_STAYROOT|TOYFLAG_NOHELP))\n" + "\n".join(row[1] for row in rows) + "\n"


def option_strings(
    source_root: pathlib.Path, target_cc: list[str], config: str, newtoys: str, tag: str
) -> dict[str, str]:
    """Run newtoys.h through the preprocessor and collect each command's option string.

    Pure macro expansion over generated text: the only header reached is lib/toyflags.h, which is
    a list of bit defines. The target compiler is used because upstream uses $CC, not because
    anything here depends on the target.
    """
    source = (
        (f'#define NEWTOY(aa,bb,cc) aa {tag} bb\n#define OLDTOY(...)\n#include "lib/toyflags.h"\n') + config + newtoys
    )

    expanded = run([*target_cc, "-E", "-I", str(source_root), "-x", "c", "-"], source)

    found = {}
    for line in expanded.splitlines():
        # Glue the adjacent string literals a USE_x() inside an option string leaves behind.
        line = re.sub(r'" *"', "", line)
        if line.startswith("#") or not line.strip():
            continue
        if match := re.match(rf"^(\S+) {tag} (.*)$", line):
            # A command with no options expands to 0 or NULL; mkflags wants a quoted blank.
            found[match[1]] = match[2] if '"' in match[2] else '" "'
    return found


def flags_header(
    source_root: pathlib.Path, work: pathlib.Path, host_cc: str, target_cc: list[str], config: str, newtoys: str
) -> str:
    """FLAG_x bit assignments, from two preprocessor passes fed to mkflags.

    The first pass is the configuration as built and the second is every command switched on. Both
    are needed: a command shares its C file with commands that may be off, and the bits it indexes
    have to stay where the whole-tree numbering put them.
    """
    # Pass B is allyesconfig, which is what appending __VA_ARGS__ to the empty USE_x/SKIP_x makes.
    everything = re.sub(r"(?m)^(#define (?:USE|SKIP)_.*\([^)]*\))$", r"\1 __VA_ARGS__", config)

    built = option_strings(source_root, target_cc, config, newtoys, "A")
    every = option_strings(source_root, target_cc, everything, newtoys, "B")

    blank = '" "'
    triplets = "".join(f"{name} {built.get(name, blank)} {every[name]}\n" for name in sorted(every))

    mkflags = build_tool(source_root, work, host_cc, "mkflags")
    return run([str(mkflags)], triplets)


def globals_header(sources: list[pathlib.Path]) -> str:
    """Each command's GLOBALS() block as a struct, and the union of all of them.

    The struct is named after the FOR_x define that precedes the block in the same file, which is
    how a file holding several commands gets one struct per command.
    """
    structs: list[str] = []
    names: list[str] = []
    for path in sources:
        current = None
        inside = False
        for line in read(path).splitlines():
            if match := re.match(r"^#define[ \t]*FOR_([^ \t]*)", line):
                current = match[1]
            elif line.startswith("GLOBALS("):
                inside = True
                names.append(current)
                structs.append(f"struct {current}_data {{")
            elif inside and line.startswith(")"):
                inside = False
                structs.append("};\n")
            elif inside:
                structs.append(line)

    union = ["extern union global_union {"]
    union += [f"\tstruct {name}_data {name};" for name in names]
    union.append("} this;")

    return "\n".join(structs + union) + "\n"


def tags_header(source_root: pathlib.Path) -> str:
    """Index and bit macros for each TAGGED_ARRAY(), over the whole tree rather than what is built.

    Past thirty-one entries the bit has to be a long long, which is the LL upstream appends.
    """
    out: list[str] = []
    for path in toy_sources(source_root):
        inside = False
        head = ""
        index = 0
        for line in read(path).splitlines():
            if match := re.search(r"TAGGED_ARRAY\(([^,]*),", line):
                inside = True
                head = re.sub(r"[^\w]", "_", match[1])
                index = 0
                continue
            if not inside:
                continue
            if line.startswith(")"):
                inside = False
                continue
            for entry in re.findall(r'\{"([^"]*)"', line):
                name = head + re.sub(r"[^\w]", "_", entry)
                width = "LL" if index >= 31 else ""
                # The padding is upstream's `printf %*s` field width, kept so that a diff
                # against a native build stays empty.
                out.append(f"#define {name}{' ' * max(0, 32 - len(name))}{index}")
                out.append(f"#define _{name}{' ' * max(0, 31 - len(name))}(1{width}<<{index})")
                index += 1
    return "\n".join(out) + "\n"


def selected_sources(source_root: pathlib.Path, resolved: str) -> list[pathlib.Path]:
    """main.c, lib/, and the command files the config actually switches on.

    A file is in if it declares a NEWTOY/OLDTOY under a USE_x that resolved to on. Compiling the
    rest would be compiling command bodies nothing can reach, and several of them do not build
    against this C library at all.
    """
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    names = "|".join(sorted(enabled))
    pattern = re.compile(rf"^USE_({names})\(.*TOY\(", re.MULTILINE)

    selected = [source_root / "main.c"]
    # lib/portability.c is replaced by the port's own; it is Linux-or-BSD and this is neither.
    selected += sorted(p for p in (source_root / "lib").glob("*.c") if p.name != "portability.c")
    selected += [path for path in toy_sources(source_root) if pattern.search(read(path))]
    return selected


def alias_file(resolved: str, source_root: pathlib.Path) -> str:
    """A zsh function per command, standing in for the symlinks upstream expects.

    Upstream reaches each command through a name that links to the one multicall binary. That was
    impossible while the only writable format was FAT; desktopfs holds symlinks, so what is left is
    the other half -- the shell finding the name on PATH and the binary being entered with that name
    as its own. Until then a function does the same job from the other end.

    Generated from the resolved config rather than written by hand so that it cannot name a
    command the binary does not carry.
    """
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    commands = set()
    for path in toy_sources(source_root):
        for line in read(path).splitlines():
            match = re.match(r"^USE_([A-Z0-9_]+)\(.*TOY\(([^,]*),", line)
            if match and (match[1] in enabled):
                commands.add(match[2].strip())

    lines = [
        "# Generated by tools/toybox-port.py. The commands are one multicall binary, and this gives",
        "# each of them a name from the shell's end rather than through the symlinks upstream",
        "# expects. Names zsh already has as builtins are left alone.",
        "",
    ]
    # ':' and '[' are commands but not names a function can be given, and zsh has both anyway.
    named = {name for name in commands if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_-]*", name)}
    lines += [f'{name}() {{ toybox {name} "$@"; }}' for name in sorted(named - ZSH_BUILTINS)]
    return "\n".join(lines) + "\n"


def write_outputs(outputs: dict[str, pathlib.Path], generated: dict[str, str]) -> None:
    """The flat headers, plus the generated/ directory that eleven command sources include."""
    for name, contents in generated.items():
        write(outputs[f"toybox-{name}.h"], contents)

    directory = next(iter(outputs.values())).parent / "generated"
    directory.mkdir(exist_ok=True)
    for name in generated:
        write(directory / f"{name}.h", f'#include "../toybox-{name}.h"\n')


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source_root", type=pathlib.Path)
    parser.add_argument("port_root", type=pathlib.Path)
    parser.add_argument("--host-cc", default="cc")
    parser.add_argument("--target-cc", default="")
    parser.add_argument("--sources", action="store_true")
    parser.add_argument("outputs", nargs="*", type=pathlib.Path)
    arguments = parser.parse_args()

    # kconfig and the preprocessor passes run with a working directory of their own, so every
    # path handed to them has to be absolute before it gets there.
    source_root = arguments.source_root.resolve()
    port_root = arguments.port_root.resolve()
    if not (source_root / "toys.h").exists():
        raise SystemExit(
            "The toybox submodule is empty. Populate it with:\n    git submodule update --init external/toybox"
        )

    with tempfile.TemporaryDirectory() as name:
        work = pathlib.Path(name)
        resolved = resolve_config(source_root, port_root, work, arguments.host_cc)

        if arguments.sources:
            print("\n".join(str(path) for path in selected_sources(source_root, resolved)))
            return

        config = config_header(resolved)
        newtoys = newtoys_header(source_root)
        target_cc = arguments.target_cc.split(";") if arguments.target_cc else [arguments.host_cc]

        generated = {
            "config": config,
            "newtoys": newtoys,
            "flags": flags_header(source_root, work, arguments.host_cc, target_cc, config, newtoys),
            "globals": globals_header(selected_sources(source_root, resolved)),
            "tags": tags_header(source_root),
            "help": run([str(work / "kconfig"), "-h"], cwd=work),
        }

    outputs = {path.name: path for path in arguments.outputs}
    write_outputs(outputs, generated)
    write(outputs["zshrc"], alias_file(resolved, source_root))


if __name__ == "__main__":
    main()
