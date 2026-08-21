#!/usr/bin/env python3
"""Format and lint the Desktop tree.

One entry point for three tools, so that nobody has to remember which one owns
which file type:

    C / C++ / headers    clang-format   (.clang-format)
    Python               ruff           (ruff.toml)
    meson.build          meson format   (meson.format)

Usage:

    tools/format.py                  reformat everything that is out of shape
    tools/format.py --check          report only, non-zero exit -- for CI
    tools/format.py --staged         reformat staged files, then restage them
    tools/format.py --lint           run clang-tidy over changed C/C++ files
    tools/format.py --lint --all     lint all configured first-party sources

Vendored third-party source is excluded (see VENDORED below). Those trees also
carry a `.clang-format` with `DisableFormat: true`, so an editor formatting on
save will not touch them either. Note that `.clang-format-ignore` does NOT work
in clang-format 22 -- it is parsed and then silently disregarded -- which is why
the exclusion is expressed twice rather than in one ignore file.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

# Repository root -- this file lives in tools/.
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Third-party source, imported verbatim. Reformatting it would destroy the diff
# against upstream and make future re-imports painful.
#
# Keep in sync with the `DisableFormat: true` sentinel .clang-format files, with
# extend-exclude in ruff.toml, and with ExcludeHeaderFilterRegex in .clang-tidy.
VENDORED = (
    "build-x86_64/",
    "build-aarch64/",
    "binaries/",
    # The llvm-project submodule. `git ls-files` does not descend into a
    # submodule, so --all never reaches it anyway; this entry is what stops an
    # explicit `tools/format.py external/llvm-project/...` from reformatting
    # tens of thousands of upstream files. It carries no sentinel
    # .clang-format of its own, because writing one would dirty the submodule
    # working tree and be reverted by the next `git submodule update`.
    # external/meson.build is ours and is still checked -- classify() tests for
    # meson.build by name before it consults this list.
    "external/",
    "common-include/musl/",
    "common-include/json/",
    "kernel/unwind/",
    "kernel/stdc/",
    "library/stdc/",
)

# Individual vendored files that sit inside otherwise first-party directories.
# These also carry a `/* clang-format off */` marker, since a directory-level
# sentinel would wrongly capture their first-party neighbours.
#
# The libunwind public headers below are the reason this list is not just the
# two crt files: they live in kernel/include alongside first-party headers, and
# their absence here is what let commit b7bb5084 reformat them by mistake. They
# carry no `/* clang-format off */` marker, unlike the crt files, because a
# marker would be a local edit to files whose whole value is being pristine --
# so an editor formatting on save can still reach them. They stop being a
# problem entirely when libunwind moves to the submodule alongside libc++.
VENDORED_FILES = (
    "library/crt/initfini.c",
    "library/crt/defs.h",
    "kernel/include/unwind.h",
    "kernel/include/libunwind.h",
    "kernel/include/__libunwind_config.h",
    "kernel/include/mach-o/compact_unwind_encoding.h",
)

C_FAMILY = (".c", ".cc", ".cpp", ".h", ".hpp", ".ipp", ".inl")
C_SOURCES = (".c", ".cc", ".cpp")

# kernel/stdc/meson.build is ours even though the source beside it is not, so
# meson files are matched by name rather than filtered through VENDORED.
MESON_NAMES = ("meson.build", "meson.options")

# Homebrew LLVM first: the tree is built with clang and these must be the same
# generation as the compiler, or clang-tidy will reject flags in
# compile_commands.json. Apple's clang-format is a fallback for a machine
# without Homebrew LLVM.
CLANG_SEARCH_DIRS = (
    "/opt/homebrew/opt/llvm/bin",
    "/usr/local/opt/llvm/bin",
    "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin",
)

CLANG_TIDY_DATABASES = (
    ("build-x86_64", "meson setup build-x86_64 --cross-file cross/x86_64-elf.ini"),
    ("build-aarch64", "meson setup build-aarch64 --cross-file cross/aarch64-elf.ini"),
)

# This source feeds a Meson custom target, so Meson omits it from the
# compilation database. clang-tidy can infer its command from nearby x86_64
# sources, and keeping the exception here makes that coverage explicit.
CLANG_TIDY_EXTRA_UNITS = {
    "kernel/arch/x86_64/asmoffsets.cpp": ("build-x86_64",),
}


def find_tool(name: str, *, required: bool = True) -> str | None:
    """Locate a binary on PATH, then in the known LLVM install locations."""
    found = shutil.which(name)
    if found:
        return found
    for directory in CLANG_SEARCH_DIRS:
        candidate = os.path.join(directory, name)
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate
    if required:
        hint = {
            "clang-format": "brew install llvm",
            "clang-tidy": "brew install llvm",
            "ruff": "brew install ruff",
            "meson": "brew install meson",
        }.get(name, "")
        sys.stderr.write(f"format: {name} not found on PATH{'.' if not hint else f'. Install it with: {hint}'}\n")
    return None


def git(*args: str) -> list[str]:
    """Run a git command in the repository root and return its output lines."""
    result = subprocess.run(
        ["git", *args],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=True,
    )
    return [line for line in result.stdout.split("\0") if line]


def is_vendored(path: str) -> bool:
    return path.startswith(VENDORED) or path in VENDORED_FILES


def tracked_files() -> list[str]:
    return git("ls-files", "-z")


def staged_files() -> list[str]:
    """Files staged for commit, excluding deletions."""
    return git("diff", "--cached", "--name-only", "--diff-filter=ACMR", "-z")


def changed_files() -> list[str]:
    """Tracked and untracked worktree changes, excluding deletions."""
    changed = git("diff", "--name-only", "--diff-filter=ACMR", "-z", "HEAD")
    changed += git("ls-files", "--others", "--exclude-standard", "-z")
    return sorted(set(changed))


def partially_staged() -> set[str]:
    """Files whose worktree content differs from what is staged.

    Reformatting these and running `git add` would sweep unstaged edits into the
    commit, which is not something a formatting hook should ever do silently.
    """
    return set(git("diff", "--name-only", "-z"))


def classify(paths: list[str]) -> tuple[list[str], list[str], list[str]]:
    """Split paths into (c_family, python, meson), dropping vendored source."""
    c_family, python, meson = [], [], []
    for path in paths:
        if not os.path.isfile(os.path.join(ROOT, path)):
            continue  # staged rename/delete whose target is gone
        name = os.path.basename(path)
        extension = os.path.splitext(path)[1]
        # Build definitions are ours even when they sit next to vendored source
        # -- kernel/stdc/meson.build describes how we compile musl, and we wrote
        # it. So the vendored check comes after the meson check, not before.
        if name in MESON_NAMES:
            meson.append(path)
        elif is_vendored(path):
            continue
        elif extension in C_FAMILY:
            c_family.append(path)
        elif extension == ".py":
            python.append(path)
    return c_family, python, meson


def run_clang_format(tool: str, paths: list[str], check: bool) -> tuple[int, list[str]]:
    """Format C/C++ files. Returns (failure_count, offending_paths)."""
    if not paths:
        return 0, []

    def one(path: str) -> str | None:
        if check:
            # --dry-run reports to stderr and still exits 0, so compare instead.
            result = subprocess.run(
                [tool, "--style=file", path],
                cwd=ROOT,
                capture_output=True,
                check=False,
            )
            if result.returncode != 0:
                sys.stderr.write(result.stderr.decode(errors="replace"))
                return path
            with open(os.path.join(ROOT, path), "rb") as handle:
                if handle.read() != result.stdout:
                    return path
            return None
        result = subprocess.run(
            [tool, "--style=file", "-i", path],
            cwd=ROOT,
            capture_output=True,
            check=False,
        )
        if result.returncode != 0:
            sys.stderr.write(result.stderr.decode(errors="replace"))
            return path
        return None

    with ThreadPoolExecutor() as pool:
        offenders = [path for path in pool.map(one, paths) if path]
    return len(offenders), offenders


def run_ruff(tool: str, paths: list[str], check: bool) -> tuple[int, list[str]]:
    """Format and lint Python. Returns (failure_count, offending_paths)."""
    if not paths:
        return 0, []
    failures = 0
    offenders: list[str] = []

    format_args = ["--check"] if check else []
    result = subprocess.run([tool, "format", *format_args, *paths], cwd=ROOT, check=False)
    if result.returncode != 0:
        failures += 1
        offenders.extend(paths)

    # Lint always reports; it only rewrites when not checking.
    lint_args = [] if check else ["--fix"]
    result = subprocess.run([tool, "check", *lint_args, *paths], cwd=ROOT, check=False)
    if result.returncode != 0:
        failures += 1

    return failures, offenders


def run_meson_format(tool: str, paths: list[str], check: bool) -> tuple[int, list[str]]:
    """Format meson.build / meson.options. Returns (failure_count, offenders)."""
    if not paths:
        return 0, []
    if not check:
        result = subprocess.run([tool, "format", "--inplace", *paths], cwd=ROOT, check=False)
        return (1, []) if result.returncode != 0 else (0, [])

    # --check-only is silent and reports a single exit code for the whole batch,
    # so run it per file to say which one is actually out of shape.
    offenders = []
    for path in paths:
        result = subprocess.run(
            [tool, "format", "--check-only", path],
            cwd=ROOT,
            capture_output=True,
            check=False,
        )
        if result.returncode != 0:
            offenders.append(path)
    return len(offenders), offenders


def clang_tidy_units() -> dict[str, set[str]] | None:
    """Load tracked, first-party translation units from each build database."""
    tracked = set(tracked_files())
    databases: dict[str, set[str]] = {}

    for build_name, setup_command in CLANG_TIDY_DATABASES:
        database_path = os.path.join(ROOT, build_name, "compile_commands.json")
        if not os.path.isfile(database_path):
            sys.stderr.write(
                f"format: {build_name}/compile_commands.json not found. Configure first with:\n    {setup_command}\n"
            )
            return None

        try:
            with open(database_path, encoding="utf-8") as handle:
                commands = json.load(handle)
        except (OSError, json.JSONDecodeError) as error:
            sys.stderr.write(f"format: cannot read {build_name}/compile_commands.json: {error}\n")
            return None

        units: set[str] = set()
        for command in commands:
            source = command.get("file")
            if not isinstance(source, str):
                continue
            if not os.path.isabs(source):
                directory = command.get("directory")
                if not isinstance(directory, str):
                    directory = os.path.join(ROOT, build_name)
                source = os.path.join(directory, source)
            relative = os.path.relpath(os.path.realpath(source), ROOT)
            if relative in tracked and not is_vendored(relative) and os.path.splitext(relative)[1] in C_SOURCES:
                units.add(relative)
        databases[build_name] = units

    for source, build_names in CLANG_TIDY_EXTRA_UNITS.items():
        if source not in tracked:
            continue
        for build_name in build_names:
            databases[build_name].add(source)

    return databases


def run_clang_tidy(tool: str, paths: list[str], all_files: bool) -> int:
    """Run clang-tidy with every source's architecture-specific build flags."""
    if not paths and not all_files:
        print("format: no changed C/C++ files to lint")
        return 0

    databases = clang_tidy_units()
    if databases is None:
        return 1

    requested = {
        os.path.relpath(os.path.realpath(path if os.path.isabs(path) else os.path.join(ROOT, path)), ROOT)
        for path in paths
    }
    has_header = any(os.path.splitext(path)[1] not in C_SOURCES for path in requested)

    if all_files or has_header:
        tasks = {(build_name, source) for build_name, units in databases.items() for source in units}
        if has_header and not all_files:
            print("format: header changes require checking every configured translation unit")
    else:
        tasks = {
            (build_name, source) for source in requested for build_name, units in databases.items() if source in units
        }
        covered = {source for _, source in tasks}
        missing = sorted(requested - covered)
        if missing:
            sys.stderr.write(
                "format: these sources are not present in a supported compilation database:\n"
                + "".join(f"    {source}\n" for source in missing)
                + "format: reconfigure Meson after adding a source, or lint a supported target.\n"
            )
            return 1

    ordered_tasks = sorted(tasks)
    print(
        f"format: clang-tidy on {len(ordered_tasks)} architecture/source pair(s) -- this is slow, it compiles each one",
        flush=True,
    )

    def one(task: tuple[str, str]) -> tuple[int, str, str]:
        build_name, source = task
        result = subprocess.run(
            [tool, "-p", os.path.join(ROOT, build_name), "--quiet", source],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        return result.returncode, result.stdout, result.stderr

    with ThreadPoolExecutor(max_workers=min(8, len(ordered_tasks) or 1)) as pool:
        results = list(pool.map(one, ordered_tasks))

    failures = 0
    for (build_name, source), (returncode, stdout, stderr) in zip(ordered_tasks, results, strict=True):
        if stdout:
            sys.stdout.write(stdout)
        if stderr:
            sys.stderr.write(stderr)
        if returncode:
            failures += 1
            if not stdout and not stderr:
                sys.stderr.write(f"format: clang-tidy failed for {source} using {build_name}\n")
    return failures


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="report only; exit non-zero if anything is unformatted")
    parser.add_argument("--staged", action="store_true", help="operate on staged files and restage them")
    parser.add_argument("--lint", action="store_true", help="run clang-tidy instead of formatting")
    parser.add_argument(
        "--all", action="store_true", help="with --lint, cover all configured first-party sources rather than changes"
    )
    parser.add_argument("paths", nargs="*", help="limit to these paths")
    options = parser.parse_args()

    if options.all and not options.lint:
        parser.error("--all is only valid with --lint")
    if options.all and (options.paths or options.staged):
        parser.error("--all cannot be combined with paths or --staged")

    if options.staged:
        candidates = staged_files()
        blocked = partially_staged() & set(candidates)
        if blocked and not options.check and not options.lint:
            sys.stderr.write(
                "format: these files have unstaged changes as well as staged ones:\n"
                + "".join(f"    {path}\n" for path in sorted(blocked))
                + "format: refusing to reformat them, because restaging would pull the\n"
                "        unstaged edits into your commit. Run `tools/format.py` yourself,\n"
                "        stage what you want, and commit again.\n"
            )
            return 1
    elif options.paths:
        candidates = options.paths
    elif options.lint and not options.all:
        candidates = changed_files()
    else:
        candidates = tracked_files()

    c_family, python, meson = classify(candidates)

    if options.lint:
        tidy = find_tool("clang-tidy")
        if not tidy:
            return 1
        return 1 if run_clang_tidy(tidy, c_family, options.all) else 0

    failures = 0
    offenders: list[str] = []

    if c_family:
        clang_format = find_tool("clang-format")
        if not clang_format:
            return 1
        count, bad = run_clang_format(clang_format, c_family, options.check)
        failures += count
        offenders += bad

    if python:
        ruff = find_tool("ruff")
        if not ruff:
            return 1
        count, bad = run_ruff(ruff, python, options.check)
        failures += count
        offenders += bad

    if meson:
        meson_tool = find_tool("meson")
        if not meson_tool:
            return 1
        count, bad = run_meson_format(meson_tool, meson, options.check)
        failures += count
        offenders += bad

    if options.check:
        if failures:
            if offenders:
                sys.stderr.write("format: these files are not formatted:\n")
                sys.stderr.write("".join(f"    {path}\n" for path in sorted(set(offenders))))
            sys.stderr.write("format: run `tools/format.py` to fix.\n")
            return 1
        print(f"format: {len(c_family) + len(python) + len(meson)} file(s) already formatted")
        return 0

    if options.staged and (c_family or python or meson):
        # Restage whatever the formatters rewrote. Safe because partially staged
        # files were rejected above.
        subprocess.run(["git", "add", "--", *c_family, *python, *meson], cwd=ROOT, check=False)

    print(f"format: processed {len(c_family)} C/C++, {len(python)} Python, {len(meson)} meson file(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
