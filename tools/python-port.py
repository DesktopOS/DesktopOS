#!/usr/bin/env python3
"""Generate CPython source lists, built-in module tables and frozen modules.
Read upstream Makefile.pre.in and Modules/Setup files, using the target choices
in ports/python. Run upstream _freeze_module.py with a matching host Python
version, checked before generating bytecode.
--sources prints source paths; the default mode writes the requested outputs."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

# Object variables in Makefile.pre.in that name something this build does not have, and which
# expand to nothing rather than to a file. LIBOBJS is configure's AC_REPLACE_FUNCS list -- the
# functions it found missing on the host, which says nothing about this one. The rest are a
# platform's own additions, a tracing framework, and the perf trampoline, none of which exist here.
EMPTY_VARIABLES = frozenset(
    {
        "LIBOBJS",
        "MACHDEP_OBJS",
        "DTRACE_OBJS",
        "PLATFORM_OBJS",
        "PERF_TRAMPOLINE_OBJ",
    }
)

# How a program reaches an extension module that was not linked in: dlopen, over the Loader's
# openObject. Upstream keeps dynload_stub.c for a system without one; this is not that any more.
# See library/loader.md.
DYNLOADFILE = "dynload_shlib.o"

# In the object lists but not in the tree, because this script writes it. --sources leaves it out
# and apps/meson.build adds the generated file, the way it adds zsh's four patched sources.
GENERATED_OBJECTS = frozenset({"Modules/config.o"})

# Where the frozen bytecode has to appear for the two files that include it. Python/frozen.c asks
# for "frozen_modules/<name>.h" and Modules/getpath.c for "Python/frozen_modules/getpath.h", so
# the same generated header is reachable under both spellings.
FROZEN_INCLUDE_DIRECTORIES = ("frozen_modules", "Python/frozen_modules")


def read(path: pathlib.Path) -> str:
    return path.read_text(encoding="utf-8")


def makefile_variables(source_root: pathlib.Path) -> dict[str, str]:
    """Every `NAME= value` in Makefile.pre.in, with continuations joined.

    Upstream's own object lists, which is what makes them worth reading rather than copying: a
    release that adds a file to Python/ adds it here too.
    """
    text = read(source_root / "Makefile.pre.in")
    text = re.sub(r"\\\n", " ", text)

    variables: dict[str, str] = {}
    for line in text.splitlines():
        matched = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)\s*=(.*)$", line)
        if matched:
            variables[matched.group(1)] = matched.group(2)
    return variables


def expand(variables: dict[str, str], text: str, seen: frozenset[str] = frozenset()) -> list[str]:
    """Resolve $(VAR) and @VAR@ into the object names they stand for.

    Substitutions configure would have made are the ones this has to decide instead, and there are
    only two kinds: a variable that stands for nothing here, and DYNLOADFILE.
    """

    def substitute(reference: re.Match[str]) -> str:
        name = reference.group(1) or reference.group(2)
        if name in EMPTY_VARIABLES:
            return ""

        # A variable whose whole value is its own @NAME@ is one configure fills in and nothing
        # else does -- LIBHACL_BLAKE2_SIMD128_OBJS is the BLAKE2 that needs a vector unit
        # configure has decided the target has. There is no configure here, so it stands for
        # nothing. Anything this build genuinely needs is set outright before expansion instead,
        # the way DYNLOADFILE and MODOBJS are.
        if variables.get(name, "").strip() == f"@{name}@":
            return ""

        if name in seen:
            raise SystemExit(f"Makefile.pre.in: {name} expands through itself")
        if name not in variables:
            raise SystemExit(f"Makefile.pre.in: no such variable {name}")
        return " ".join(expand(variables, variables[name], seen | {name}))

    # Within a word rather than only as one: Python/$(DYNLOADFILE) is a path whose last component
    # is the variable, and PYTHON_OBJS names it that way.
    resolved = re.sub(r"\$\(([A-Za-z_][A-Za-z0-9_]*)\)|@([A-Za-z_][A-Za-z0-9_]*)@", substitute, text)
    return resolved.split()


def objects_to_sources(source_root: pathlib.Path, objects: list[str]) -> list[pathlib.Path]:
    """`Python/ceval.o` is `Python/ceval.c`, and it has to be there."""
    sources = []
    for name in objects:
        if name in GENERATED_OBJECTS:
            continue
        # Python/$(DYNLOADFILE) survives expansion as a path with a variable already resolved.
        source = source_root / (name[:-2] + ".c") if name.endswith(".o") else source_root / name
        if not source.exists():
            raise SystemExit(f"{source} does not exist; the object lists and the tree disagree")
        sources.append(source)
    return sources


def setup_modules(source_root: pathlib.Path, name: str) -> dict[str, list[str]]:
    """Parse a Modules/Setup template into module name -> the sources it is built from.

    Lines are `[@MODULE_X_TRUE@]name source.c...`. The guard says whether *configure* would have
    built it; which modules this port wants is ports/python/modules.list's answer, so the guard is
    stripped and the line kept.
    """
    modules: dict[str, list[str]] = {}
    for line in read(source_root / "Modules" / name).splitlines():
        line = re.sub(r"^@[A-Za-z0-9_]+@", "", line.strip())
        if not line or line.startswith(("#", "*")):
            continue
        words = line.split()
        sources = [word for word in words[1:] if word.endswith(".c")]
        if sources:
            modules[words[0]] = sources
    return modules


def selected_modules(
    source_root: pathlib.Path, port_root: pathlib.Path, variables: dict[str, str]
) -> tuple[list[str], list[pathlib.Path], dict[str, list[pathlib.Path]]]:
    """The built-in module names, the sources behind them, and the shared ones by name.

    The bootstrap set comes from upstream and the port states its deltas, so that a release which
    adds a module the interpreter cannot start without brings it along rather than failing to
    link. A `shared` line takes a module out of that link and into an object of its own, which the
    import system opens when something asks for it.
    """
    bootstrap = setup_modules(source_root, "Setup.bootstrap.in")
    stdlib = setup_modules(source_root, "Setup.stdlib.in")

    names = list(bootstrap)
    sources: list[pathlib.Path] = []
    extra_objects: list[str] = []
    provided: set[str] = set()
    shared: dict[str, list[pathlib.Path]] = {}

    for line in read(port_root / "modules.list").splitlines():
        words = line.split("#", 1)[0].split()
        if not words:
            continue

        if words[0] == "shared":
            # An object of its own rather than a name in the built-in table. Its support objects
            # go into that object, so two shared modules naming the same variable each carry a
            # copy -- which is what keeps a module a file somebody can open on its own.
            name = words[1]
            if name in names:
                raise SystemExit(f"modules.list shares {name}, which the bootstrap set builds in")
            if name in stdlib:
                module = [source_root / "Modules" / source for source in stdlib[name]]
            else:
                raise SystemExit(f"modules.list shares {name}, which is not in Setup.stdlib.in")
            for variable in words[2:]:
                module.extend(objects_to_sources(source_root, expand(variables, f"$({variable})")))
            shared[name] = list(dict.fromkeys(module))
            continue

        if words[0] == "port":
            # A module this port writes itself, in place of an upstream one that cannot work here.
            # It goes in the built-in table like any other, but its source is first-party and is
            # named in apps/meson.build rather than coming out of a Setup template.
            name = words[1]
            if name in names:
                names.remove(name)
            names.append(name)
            provided.add(name)
            continue

        if words[0] == "exclude":
            name = words[1]
            if name not in bootstrap:
                raise SystemExit(
                    f"modules.list excludes {name}, which is no longer in Setup.bootstrap.in."
                    " Upstream renamed or dropped it; say so here rather than leaving the line to"
                    " do nothing."
                )
            names.remove(name)
        else:
            name = words[0]
            if name in names:
                raise SystemExit(f"modules.list adds {name}, which the bootstrap set already has")
            if name not in stdlib:
                raise SystemExit(f"modules.list adds {name}, which is not in Setup.stdlib.in")
            names.append(name)
            for variable in words[1:]:
                extra_objects.extend(expand(variables, f"$({variable})"))

    for name in names:
        if name in provided:
            continue
        for source in (bootstrap | stdlib)[name]:
            sources.append(source_root / "Modules" / source)

    # Deduplicated, keeping the first mention. The support-code variables overlap on purpose --
    # LIBHACL_HMAC_OBJS contains every hash's objects as well as its own -- so naming each module's
    # own variable beside it, which is what makes modules.list readable, would otherwise compile
    # the same file several times and collide at the link.
    sources.extend(objects_to_sources(source_root, list(dict.fromkeys(extra_objects))))
    return names, sources, shared


def shared_module_list(source_root: pathlib.Path, port_root: pathlib.Path) -> list[str]:
    """One line per shared module: its name, then the sources it is built from.

    Read by apps/meson.build, which builds an object per line. Meson has no way to ask for a
    dictionary out of a command, so the shape is the flattest one that carries a name with its
    sources.
    """
    variables = makefile_variables(source_root)
    variables["DYNLOADFILE"] = DYNLOADFILE
    variables["MODOBJS"] = ""

    _, _, shared = selected_modules(source_root, port_root, variables)
    return [" ".join([name, *(str(source) for source in sources)]) for name, sources in shared.items()]


def source_list(source_root: pathlib.Path, port_root: pathlib.Path) -> list[pathlib.Path]:
    """Every .c the interpreter is built from.

    LIBRARY_OBJS is upstream's own name for it, less MODOBJS -- the modules configure chose, which
    is the one question this port answers for itself.
    """
    variables = makefile_variables(source_root)
    variables["DYNLOADFILE"] = DYNLOADFILE
    variables["MODOBJS"] = ""

    _, module_sources, _ = selected_modules(source_root, port_root, variables)
    core = objects_to_sources(source_root, expand(variables, "$(LIBRARY_OBJS)"))
    return core + module_sources


def config_c(source_root: pathlib.Path, port_root: pathlib.Path, names: list[str]) -> str:
    """The _PyImport_Inittab, which upstream's makesetup builds by editing Modules/config.c.in.

    It is a shell script that rewrites the template around two marker comments. The template is
    what carries the entries that are not modules of their own -- marshal, _imp, builtins, sys --
    so it is edited here rather than written out, for the same reason the object lists are read
    rather than copied.
    """
    template = read(source_root / "Modules" / "config.c.in")

    declarations = "".join(f"extern PyObject* PyInit_{name}(void);\n" for name in names)
    entries = "".join(f'    {{"{name}", PyInit_{name}}},\n' for name in names)

    template = template.replace("/* -- ADDMODULE MARKER 1 -- */", declarations.rstrip("\n"))
    template = template.replace("/* -- ADDMODULE MARKER 2 -- */", entries.rstrip("\n"))
    return template


def frozen_modules(source_root: pathlib.Path) -> list[tuple[str, pathlib.Path, str]]:
    """The (name, source, header) triples, read off the rules that make them.

    Python/frozen.c has a fixed include list and a fixed table, so the set is upstream's rather
    than this port's -- including the four test modules, which frozen.c names unconditionally.
    """
    text = re.sub(r"\\\n", " ", read(source_root / "Makefile.pre.in"))

    modules = []
    for recipe in re.finditer(
        r"^\t\$\(FREEZE_MODULE[A-Z_]*\) (\S+) \$\(srcdir\)/(\S+) Python/frozen_modules/(\S+)$",
        text,
        re.MULTILINE,
    ):
        name, source, header = recipe.groups()
        modules.append((name, source_root / source, header))

    if not modules:
        raise SystemExit("Makefile.pre.in has no frozen module rules; the recipe shape changed")
    return modules


def stdlib_exclusions(port_root: pathlib.Path) -> set[str]:
    names = set()
    for line in read(port_root / "stdlib.list").splitlines():
        name = line.split("#", 1)[0].strip()
        if name:
            names.add(name)
    return names


def write_stdlib(source_root: pathlib.Path, port_root: pathlib.Path, output: pathlib.Path) -> None:
    """Write the standard library as one zip, which CPython's own zipimport reads.

    One file rather than some thousands of them. The system volume is written by
    tools/mkdesktopfs.py an entry at a time, it is sealed once written, and nothing on it can be
    changed afterwards -- so a library that is a directory tree would be thousands of arguments to
    that tool and thousands of records in the image, to hold something that is never edited. A zip
    is what CPython already knows how to import out of.

    Stored, not deflated: there is no zlib in this build, so zipimport could not inflate an entry.
    That costs nothing, because the volume compresses what it holds anyway -- see the --compress in
    meson.build's desktop_command.

    Bytecode goes in beside the source. The bytecode is what makes start-up not a compile of the
    whole import chain, and the source is what lets a traceback show the line it names. Compiling
    happens here, on the build machine, because /Desktop is sealed and nothing could write a
    __pycache__ next to a module at run time.
    """
    check_interpreter(source_root)

    library = source_root / "Lib"
    excluded = stdlib_exclusions(port_root)
    unused = set(excluded)

    sources = []
    for path in sorted(library.rglob("*.py")):
        relative = path.relative_to(library)
        parts = relative.parts
        # A name matches the module it names and everything under a package of that name.
        matched = {parts[0], parts[0].removesuffix(".py"), str(relative)} & excluded
        if "__pycache__" in parts:
            continue
        if matched:
            unused -= matched
            continue
        sources.append((relative, path))

    if unused:
        raise SystemExit(
            f"stdlib.list excludes {', '.join(sorted(unused))}, which upstream's Lib/ no longer"
            " has. Say so there rather than leaving a line that does nothing."
        )

    import compileall
    import py_compile
    import zipfile

    del compileall  # imported only to fail early if the build interpreter is cut down

    output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(output, "w", zipfile.ZIP_STORED) as archive:
        for relative, path in sources:
            text = path.read_bytes()

            # A fixed date on every entry: the image is sealed by a digest of itself, so a zip that
            # embedded the build time would give a different digest for identical inputs.
            source_entry = zipfile.ZipInfo(str(relative), date_time=(1980, 1, 1, 0, 0, 0))
            source_entry.external_attr = 0o644 << 16
            archive.writestr(source_entry, text)

            compiled = output.parent / "stdlib-pyc" / relative.with_suffix(".pyc")
            compiled.parent.mkdir(parents=True, exist_ok=True)
            try:
                py_compile.compile(
                    str(path),
                    cfile=str(compiled),
                    dfile="/" + str(relative),
                    doraise=True,
                    invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH,
                )
            except py_compile.PyCompileError as error:
                raise SystemExit(f"{relative}: {error}") from error

            bytecode_entry = zipfile.ZipInfo(str(relative.with_suffix(".pyc")), date_time=(1980, 1, 1, 0, 0, 0))
            bytecode_entry.external_attr = 0o644 << 16
            archive.writestr(bytecode_entry, compiled.read_bytes())


def version(source_root: pathlib.Path) -> str:
    """`3.14`, from upstream's own header.

    The standard library is named after it, so reading it here is what keeps a submodule bump from
    leaving a zip called after the version before it.
    """
    header = read(source_root / "Include" / "patchlevel.h")
    parts = []
    for name in ("PY_MAJOR_VERSION", "PY_MINOR_VERSION"):
        matched = re.search(rf"^#define {name}\s+(\d+)$", header, re.MULTILINE)
        if not matched:
            raise SystemExit(f"patchlevel.h no longer states {name}")
        parts.append(matched.group(1))
    return ".".join(parts)


def check_interpreter(source_root: pathlib.Path) -> None:
    """The build machine's interpreter has to be the one being built.

    It compiles the frozen modules, so its bytecode is what the target reads. The magic number is
    what says the two agree, and it is in the tree as a number -- so this compares rather than
    assuming that a version string means what it looks like.
    """
    header = read(source_root / "Include" / "internal" / "pycore_magic_number.h")
    matched = re.search(r"^#define PYC_MAGIC_NUMBER (\d+)$", header, re.MULTILINE)
    if not matched:
        raise SystemExit("pycore_magic_number.h no longer states PYC_MAGIC_NUMBER")

    wanted = int(matched.group(1))
    import importlib.util

    running = int.from_bytes(importlib.util.MAGIC_NUMBER[:2], "little")
    if running != wanted:
        raise SystemExit(
            f"This interpreter writes bytecode {running} and external/cpython reads {wanted}.\n"
            f"They have to be the same build of Python: {sys.executable} is"
            f" {'.'.join(str(part) for part in sys.version_info[:3])}."
        )


def freeze(source_root: pathlib.Path, name: str, source: pathlib.Path, output: pathlib.Path) -> None:
    subprocess.run(
        [sys.executable, str(source_root / "Programs" / "_freeze_module.py"), name, str(source), str(output)],
        check=True,
    )


def write_outputs(source_root: pathlib.Path, port_root: pathlib.Path, outputs: list[pathlib.Path]) -> None:
    """Write what meson named, and the include tree the two consumers reach it through.

    Meson forbids a path separator in a custom_target output name, so the outputs are flat and the
    directories the sources spell out are written beside them -- the arrangement
    tools/toybox-port.py uses for generated/<name>.h, and for the same reason.
    """
    check_interpreter(source_root)

    wanted = {path.name: path for path in outputs}
    build_root = outputs[0].parent

    config = wanted.pop("config.c", None)
    if config is None:
        raise SystemExit("config.c was not among the outputs")
    variables = makefile_variables(source_root)
    variables["DYNLOADFILE"] = DYNLOADFILE
    variables["MODOBJS"] = ""
    names, _, _ = selected_modules(source_root, port_root, variables)
    config.write_text(config_c(source_root, port_root, names), encoding="utf-8")

    for directory in FROZEN_INCLUDE_DIRECTORIES:
        (build_root / directory).mkdir(parents=True, exist_ok=True)

    for name, source, header in frozen_modules(source_root):
        flat = wanted.pop("frozen-" + header, None)
        if flat is None:
            raise SystemExit(
                f"frozen-{header} was not among the outputs, but Makefile.pre.in freezes {name}."
                " The two lists have to agree; add it to apps/meson.build."
            )
        freeze(source_root, name, source, flat)
        for directory in FROZEN_INCLUDE_DIRECTORIES:
            (build_root / directory / header).write_text(f'#include "{flat.name}"\n', encoding="utf-8")

    if wanted:
        raise SystemExit(f"nothing generates {', '.join(sorted(wanted))}")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("source_root", type=pathlib.Path)
    parser.add_argument("port_root", type=pathlib.Path)
    parser.add_argument("--sources", action="store_true")
    parser.add_argument("--shared-modules", action="store_true")
    parser.add_argument("--frozen-outputs", action="store_true")
    parser.add_argument("--version", action="store_true")
    parser.add_argument("--stdlib", type=pathlib.Path, default=None)
    parser.add_argument("outputs", nargs="*", type=pathlib.Path)
    options = parser.parse_args()

    if options.stdlib:
        write_stdlib(options.source_root, options.port_root, options.stdlib)
    elif options.version:
        print(version(options.source_root))
    elif options.sources:
        for source in source_list(options.source_root, options.port_root):
            print(source)
    elif options.shared_modules:
        for line in shared_module_list(options.source_root, options.port_root):
            print(line)
    elif options.frozen_outputs:
        # What apps/meson.build has to declare as outputs. Asked for rather than written down, so
        # that a release which freezes one more module does not need the list edited in two places.
        for _, _, header in frozen_modules(options.source_root):
            print("frozen-" + header)
    else:
        write_outputs(options.source_root, options.port_root, options.outputs)


if __name__ == "__main__":
    main()
