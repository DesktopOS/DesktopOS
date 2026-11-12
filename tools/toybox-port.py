#!/usr/bin/env python3
"""Generate Toybox headers, source lists and installed command names.
Use upstream kconfig.c and mkflags.c for configuration and flag assignments;
implement the remaining source transformations in Python. Read upstream sources
as Latin-1 to preserve their bytes.
--sources prints compile inputs; --commands prints applet names; --rewritten prints
the upstream sources compiled from rewritten copies; the default mode writes
generated headers and those copies."""

from __future__ import annotations

import argparse
import os
import pathlib
import re
import subprocess
import tempfile

# Generated outputs, flat. Meson forbids path separators in custom_target output names, but toys.h and eleven command
# sources include these as "generated/<name>.h", so the real files are flat and a generated/ directory of one-line
# forwarders sits beside them. See write_outputs().
HEADERS = ("config", "newtoys", "flags", "globals", "tags", "help")

# Upstream sources compiled from a rewritten copy, written as toybox-<stem>.c, in place of the original.
# apps/meson.build reads this list with --rewritten.
REWRITTEN = (
    "lib/xwrap.c",
    "toys/posix/env.c",
    "toys/posix/nice.c",
    "toys/posix/tar.c",
    "toys/posix/time.c",
    "toys/posix/xargs.c",
)


def read(path: pathlib.Path) -> str:
    return path.read_text(encoding="latin-1")


def write(path: pathlib.Path, text: str) -> None:
    path.write_text(text, encoding="latin-1")


def run(command: list[str], stdin: str = "", **kwargs) -> str:
    """Latin-1 in and out, like read() and write(): help text extracted from the sources is not valid UTF-8, and a
    strict codec would fail the build.
    """
    completed = subprocess.run(command, input=stdin.encode("latin-1"), check=True, capture_output=True, **kwargs)
    return completed.stdout.decode("latin-1")


def build_tool(source_root: pathlib.Path, work: pathlib.Path, host_cc: list[str], name: str) -> pathlib.Path:
    """Compile one of upstream's self-contained host helpers."""
    binary = work / name
    subprocess.run(
        [*host_cc, "-O1", "-o", str(binary), str(source_root / "scripts" / f"{name}.c")],
        check=True,
    )
    return binary


def config_in(source_root: pathlib.Path) -> str:
    """generated/Config.in, as scripts/genconfig.sh's genconfig() function produces it.

    IS_ANDROID and IS_FDPIC are compiler builtins upstream probes for. Neither target defines them, so they are written
    as false rather than probed.
    """
    lines = [f"config IS_{name}\n\tbool\n\tdefault n\n" for name in ("ANDROID", "FDPIC")]

    toys = source_root / "toys"
    # Reverse sorted so posix comes first and example last, as upstream's `sort -s -r` does.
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


def resolve_config(source_root: pathlib.Path, port_root: pathlib.Path, work: pathlib.Path, host_cc: list[str]) -> str:
    """Expands ports/toybox/miniconfig into a full .config, as `make macos_defconfig` does.

    Every symbol must appear: config.h defines USE_x for each line, and newtoys.h uses USE_x for every command in the
    tree whether or not it is built. A missing symbol becomes an undefined function-like macro several hundred lines
    into a preprocessor pass.
    """
    write(work / "Config.in", read(source_root / "Config.in"))
    (work / "generated").mkdir(exist_ok=True)
    write(work / "generated" / "Config.in", config_in(source_root))

    miniconfig = port_root / "miniconfig"
    wanted = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", read(miniconfig), re.MULTILINE))

    kconfig = build_tool(source_root, work, host_cc, "kconfig")
    resolved = run([str(kconfig), "-n"], cwd=work, env={**os.environ, "KCONFIG_ALLCONFIG": str(miniconfig)})

    # kconfig silently drops symbols that do not exist or depend on something disabled, which only shows up much later
    # as a command missing from the binary.
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    if missing := sorted(wanted - enabled):
        raise SystemExit(
            f"{miniconfig}: these symbols did not survive kconfig: {' '.join(missing)}\n"
            "Either they do not exist or something they depend on is off."
        )

    return resolved


def config_header(resolved: str) -> str:
    """Converts .config to CFG_x/USE_x/SKIP_x, as the sed at the top of make.sh does."""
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
    """One USE_x(NEWTOY(...)) per command, the multiplexer first and the rest sorted by name.

    The sort lets toy_find() binary search the table, so it is required, not cosmetic.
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
    """Runs newtoys.h through the preprocessor and collects each command's option string.

    Pure macro expansion over generated text: the only header included is lib/toyflags.h, a list of bit definitions. The
    target compiler is used because upstream uses $CC, not because anything depends on the target.
    """
    source = (
        (f'#define NEWTOY(aa,bb,cc) aa {tag} bb\n#define OLDTOY(...)\n#include "lib/toyflags.h"\n') + config + newtoys
    )

    expanded = run([*target_cc, "-E", "-I", str(source_root), "-x", "c", "-"], source)

    found = {}
    for line in expanded.splitlines():
        # Join the adjacent string literals left by a USE_x() inside an option string.
        line = re.sub(r'" *"', "", line)
        if line.startswith("#") or not line.strip():
            continue
        if match := re.match(rf"^(\S+) {tag} (.*)$", line):
            # A command with no options expands to 0 or NULL; mkflags expects a quoted blank.
            found[match[1]] = match[2] if '"' in match[2] else '" "'
    return found


def flags_header(
    source_root: pathlib.Path, work: pathlib.Path, host_cc: list[str], target_cc: list[str], config: str, newtoys: str
) -> str:
    """FLAG_x bit assignments, from two preprocessor passes fed to mkflags.

    The first pass uses the configuration as built and the second enables every command. Both are needed: a command may
    share its C file with disabled commands, and the bits it uses must stay where the whole-tree numbering placed them.
    """
    # Pass B is allyesconfig, which appending __VA_ARGS__ to the empty USE_x/SKIP_x produces.
    everything = re.sub(r"(?m)^(#define (?:USE|SKIP)_.*\([^)]*\))$", r"\1 __VA_ARGS__", config)

    built = option_strings(source_root, target_cc, config, newtoys, "A")
    every = option_strings(source_root, target_cc, everything, newtoys, "B")

    blank = '" "'
    triplets = "".join(f"{name} {built.get(name, blank)} {every[name]}\n" for name in sorted(every))

    mkflags = build_tool(source_root, work, host_cc, "mkflags")
    return run([str(mkflags)], triplets)


def globals_header(sources: list[pathlib.Path]) -> str:
    """Each command's GLOBALS() block as a struct, and the union of all of them.

    Each struct is named after the FOR_x define preceding the block in the same file, so a file with several commands
    gets one struct per command.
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
    """Index and bit macros for each TAGGED_ARRAY(), over the whole tree rather than only what is built.

    Past 31 entries the bit must be a long long, hence the LL upstream appends.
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
                # Upstream's sed keeps the separator it inserts before every quoted tag in the name: TAGGED_ARRAY(CP,
                # {"mode"}) becomes CP_mode and _CP_mode. The underscore matters because command sources use those names
                # as bit masks.
                name = head + "_" + re.sub(r"[^\w]", "_", entry)
                width = "LL" if index >= 31 else ""
                # The padding reproduces upstream's `printf %*s` field width, so a diff against a native build is empty.
                out.append(f"#define {name}{' ' * max(0, 32 - len(name))}{index}")
                out.append(f"#define _{name}{' ' * max(0, 31 - len(name))}(1{width}<<{index})")
                index += 1
    return "\n".join(out) + "\n"


def replace_once(source: str, old: str, new: str) -> str:
    """Fails the build, rather than quietly dropping the change, if upstream no longer has the text."""
    if source.count(old) != 1:
        raise SystemExit(f"toybox-port: could not find {old!r} exactly once")
    return source.replace(old, new)


def replace_function(source: str, signature: str, replacement: str) -> str:
    """Replaces a function definition, from its signature to its closing brace."""
    start = source.find(signature)
    if start < 0 or source.count(signature) != 1:
        raise SystemExit(f"toybox-port: could not find {signature!r} exactly once")
    depth = 0
    for index in range(source.index("{", start), len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[:start] + replacement + source[index + 1 :]
    raise SystemExit(f"toybox-port: unterminated body for {signature!r}")


# xargs vforks and sets up the child before xexec(). The same setup becomes arguments to
# xpopen_both(), which ports/toybox/portability.c implements with posix_spawn: the slot variable goes
# into this process's environment, which the child is given, and standard input is the descriptor
# the child would have opened, unless -a leaves it inherited. A child that cannot be started counts
# as one that exited with 127, which waitchild() would have reported.
XARGS_CHILD = (
    """    if (!(pid = XVFORK())) {
      if (!TT.a) close(0);
      if (TT.process_slot_var)
        xsetenv(xmprintf("%s=%d", TT.process_slot_var, slot), 0);
      xopen_stdio(FLAG(o) ? "/dev/tty" : "/dev/null", O_RDONLY|O_CLOEXEC);
      xexec(out);
    }
""",
    """    if (TT.process_slot_var)
      xsetenv(xmprintf("%s=%d", TT.process_slot_var, slot), 0);
    {
      int fds[2] = {TT.a ? 0 : xopen(FLAG(o) ? "/dev/tty" : "/dev/null", O_RDONLY), 1};

      pid = xpopen_both(out, fds);
      if (fds[0]) close(fds[0]);
      if (!pid) TT.np--, toys.exitval = 127;
    }
""",
)


# env replaces itself with the command, and there is no exec. It starts the command as a child with
# the environment it built, waits, and exits with the child's status, or with upstream's 126 or 127
# when the command cannot be started. The name is resolved as every other child's is (see
# spawn_command() in ports/toybox/portability.c), so upstream's PATH search goes too.
ENV_CHILD = (
    (
        """  char **ev = toys.optargs, **ee = 0, **set QUIET, *path = getenv("PATH");
  struct string_list *sl = 0;
""",
        """  char **ev = toys.optargs, **ee = 0, **set QUIET;
""",
    ),
    (
        """      if (!strncmp(*ev, "PATH=", 5)) path=(*ev)+5;
""",
        "",
    ),
    (
        """
      // unfortunately, posix has no exec combining p and e, so do p ourselves
      if (!strchr(ex, '/') && path) {
         errno = ENOENT;
         for (sl = find_in_path(path, ex); sl; sl = sl->next)
           execve(sl->str, ev, ee ? : environ);
      } else execve(ex, ev, ee ? : environ);
      perror_msg("exec %s", ex);
      _exit(126+(errno == ENOENT));
""",
        """      pid_t pid;
      int error = spawn_command(&pid, 0, ex, ev, ee ? : environ);

      if (error) {
        errno = error;
        perror_msg("exec %s", ex);
        _exit(126+(error == ENOENT));
      }
      toys.exitval = xwaitpid(pid);
      return;
""",
    ),
)


# time vforks and execs the command it times. It starts it as a child instead, resolved as every
# other child is, and reads the child's processor time from wait4() as before. A command that
# cannot be started is reported with upstream's 126 or 127, as its child would have exited, but
# with no times printed.
TIME_CHILD = (
    """  if (!(pid = XVFORK())) xexec(toys.optargs);
""",
    """  if ((ii = spawn_command(&pid, 0, *toys.optargs, toys.optargs, environ))) {
    errno = ii;
    perror_msg("exec %s", *toys.optargs);
    toys.exitval = 126+(ii == ENOENT);
    return;
  }
""",
)


# nice changes its own niceness and replaces itself with the command. It starts the command as a
# child instead, which starts at nice's lowered level (childPriority() in user-include/base/spawn.h),
# waits, and exits with the child's status, or with upstream's 126 or 127 when the command cannot be
# started, as env does.
NICE_CHILD = (
    """  xexec(toys.optargs);
""",
    """  pid_t pid;
  int error = spawn_command(&pid, 0, *toys.optargs, toys.optargs, environ);

  if (error) {
    errno = error;
    perror_msg("exec %s", *toys.optargs);
    toys.exitval = 126+(error == ENOENT);
    return;
  }
  toys.exitval = xwaitpid(pid);
""",
)


# tar reading a compressed archive it cannot seek back in moves the decompressor's input pipe to
# descriptor zero, so the copy of itself that unpacks the decompressor's output does not inherit a
# spare end of it, and then reads the rest of the archive from TT.fd. When the archive is standard
# input, TT.fd is that zero, now the pipe's write end, so only the 512 bytes read to detect the
# compression reach the decompressor. Upstream's tests pass because their archives are smaller than
# that. The archive's descriptor is kept by moving it first.
TAR_STANDARD_INPUT = (
    """        // dirty trick: move gzip input pipe to stdin so child closes spare copy
        dup2(pipefd[0], 0);
""",
    """        // dirty trick: move gzip input pipe to stdin so child closes spare copy
        if (!TT.fd) TT.fd = xdup(0);
        dup2(pipefd[0], 0);
""",
)


def rewritten_sources(source_root: pathlib.Path, resolved: str) -> dict[str, str]:
    """The REWRITTEN files' replacements, by stem.

    A command that is not built gets an empty file, since its GLOBALS() block is then absent from
    globals.h and the command would not compile.
    """
    xwrap = replace_function(
        read(source_root / "lib" / "xwrap.c"),
        "pid_t xpopen_setup(char **argv, int *pipes, void (*callback)(char **argv))",
        "// xpopen_setup() is ports/toybox/portability.c's, which starts the child with posix_spawn.",
    )

    xargs = ""
    if re.search(r"^CONFIG_XARGS=y", resolved, re.MULTILINE):
        xargs = replace_once(read(source_root / "toys" / "posix" / "xargs.c"), *XARGS_CHILD)

    env = ""
    if re.search(r"^CONFIG_ENV=y", resolved, re.MULTILINE):
        env = read(source_root / "toys" / "posix" / "env.c")
        for old, new in ENV_CHILD:
            env = replace_once(env, old, new)

    nice = ""
    if re.search(r"^CONFIG_NICE=y", resolved, re.MULTILINE):
        nice = replace_once(read(source_root / "toys" / "posix" / "nice.c"), *NICE_CHILD)

    time = ""
    if re.search(r"^CONFIG_TIME=y", resolved, re.MULTILINE):
        time = replace_once(read(source_root / "toys" / "posix" / "time.c"), *TIME_CHILD)

    tar = ""
    if re.search(r"^CONFIG_TAR=y", resolved, re.MULTILINE):
        tar = replace_once(read(source_root / "toys" / "posix" / "tar.c"), *TAR_STANDARD_INPUT)

    return {"xwrap": xwrap, "env": env, "nice": nice, "tar": tar, "time": time, "xargs": xargs}


def selected_sources(source_root: pathlib.Path, resolved: str) -> list[pathlib.Path]:
    """main.c, lib/, and the command files the configuration enables.

    A file is included if it declares a NEWTOY/OLDTOY under a USE_x that is enabled. The rest would compile unreachable
    command bodies, and several do not build against this C library.
    """
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    names = "|".join(sorted(enabled))
    pattern = re.compile(rf"^USE_({names})\(.*TOY\(", re.MULTILINE)

    selected = [source_root / "main.c"]
    # lib/portability.c is replaced by the port's own, since it supports only Linux and BSD.
    selected += sorted(p for p in (source_root / "lib").glob("*.c") if p.name != "portability.c")
    selected += [path for path in toy_sources(source_root) if pattern.search(read(path))]
    return selected


def command_names(resolved: str, source_root: pathlib.Path) -> list[str]:
    """Every command the resolved configuration includes, sorted.

    The install creates links to the multicall binary under these names, so they are read from the sources rather than
    listed by hand; a name not here would be a link to a command the binary does not implement.
    """
    enabled = set(re.findall(r"^CONFIG_([A-Z0-9_]+)=y", resolved, re.MULTILINE))
    commands = set()
    for path in toy_sources(source_root):
        for line in read(path).splitlines():
            match = re.match(r"^USE_([A-Z0-9_]+)\(.*TOY\(([^,]*),", line)
            if match and (match[1] in enabled):
                commands.add(match[2].strip())

    return sorted(commands)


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
    # Each a command with its words separated by semicolons, as Meson's cmd_array() joined.
    parser.add_argument("--host-cc", default="cc")
    parser.add_argument("--target-cc", default="")
    parser.add_argument("--sources", action="store_true")
    parser.add_argument("--commands", action="store_true")
    parser.add_argument("--rewritten", action="store_true")
    parser.add_argument("outputs", nargs="*", type=pathlib.Path)

    # Intermixed, since meson passes the outputs after --host-cc, which parse_args() would reject
    # once the first two positionals have been matched.
    arguments = parser.parse_intermixed_args()

    if arguments.rewritten:
        print("\n".join(REWRITTEN))
        return

    # kconfig and the preprocessor passes run in their own working directory, so every path passed to them must be
    # absolute.
    source_root = arguments.source_root.resolve()
    port_root = arguments.port_root.resolve()
    if not (source_root / "toys.h").exists():
        raise SystemExit(
            "The toybox submodule is empty. Populate it with:\n"
            "    git submodule update --init --depth 1 external/toybox"
        )

    host_cc = arguments.host_cc.split(";")
    with tempfile.TemporaryDirectory() as name:
        work = pathlib.Path(name)
        resolved = resolve_config(source_root, port_root, work, host_cc)

        if arguments.sources:
            rewritten = {source_root / name for name in REWRITTEN}
            sources = [path for path in selected_sources(source_root, resolved) if path not in rewritten]
            print("\n".join(str(path) for path in sources))
            return

        if arguments.commands:
            print("\n".join(command_names(resolved, source_root)))
            return

        config = config_header(resolved)
        newtoys = newtoys_header(source_root)
        target_cc = arguments.target_cc.split(";") if arguments.target_cc else host_cc

        generated = {
            "config": config,
            "newtoys": newtoys,
            "flags": flags_header(source_root, work, host_cc, target_cc, config, newtoys),
            "globals": globals_header(selected_sources(source_root, resolved)),
            "tags": tags_header(source_root),
            "help": run([str(work / "kconfig"), "-h"], cwd=work),
        }
        rewritten = rewritten_sources(source_root, resolved)

    outputs = {path.name: path for path in arguments.outputs}
    write_outputs(outputs, generated)
    for stem, contents in rewritten.items():
        write(outputs[f"toybox-{stem}.c"], contents)


if __name__ == "__main__":
    main()
