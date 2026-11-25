#!/usr/bin/env python3
"""Generate the Go port's syscall tables from the SDK's headers.

    tools/go-tables.py [--go-src build/toolchain/go-src]

Writes ztypes_desktopos_<arch>.go, zerrors_desktopos_<arch>.go and zsyscall_desktopos_<arch>.go and .s in the Go
tree's src/syscall for both architectures, from the SDK each architecture's build exported (out/<arch>/sdk). Run it in
the prepared Go source (tools/toolchain.py prepare), commit there, and export the patches; see toolchain/README.md#go.

The C library is mlibc, whose headers carry Linux's numbers and layouts. Types come from cgo -godefs over
syscall/types_desktopos.go. Constants are the names Linux's syscall package has that the SDK's headers define, each
evaluated by cgo -godefs through the SDK's compiler driver rather than copied, so a value is the header's even where
it differs from Linux's. The error and signal descriptions are Linux's, matched by number, since the numbers are.
The calls are Go's own generators' work: mksyscall.pl's -desktopos mode over syscall_desktopos.go's //sys lines,
which binds each to the C library function of its name, and mkasm.go's trampolines."""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ARCHITECTURES = {"arm64": "aarch64", "amd64": "x86_64"}

# The headers constants are taken from: those Linux's mkerrors.sh reads that mlibc has.
HEADERS = [
    "sys/types.h",
    "sys/socket.h",
    "sys/stat.h",
    "sys/mman.h",
    "sys/wait.h",
    "sys/ioctl.h",
    "sys/resource.h",
    "sys/time.h",
    "sys/un.h",
    "sys/epoll.h",
    "sys/file.h",
    "sys/eventfd.h",
    "netinet/in.h",
    "netinet/ip.h",
    "netinet/tcp.h",
    "net/if.h",
    "fcntl.h",
    "errno.h",
    "signal.h",
    "termios.h",
    "poll.h",
    "unistd.h",
    "dirent.h",
]

CONST_LINE = re.compile(r"^\t(\w+)\s*=\s*(.+)$")


def linux_tables(go_src: str, arch: str) -> tuple[list[str], list[str], list[str], dict[int, str], dict[int, str]]:
    """The constant, errno and signal names of Linux's zerrors file, and its description tables by number."""
    with open(os.path.join(go_src, "src", "syscall", f"zerrors_linux_{arch}.go"), encoding="utf-8") as source:
        text = source.read()
    blocks = re.findall(r"(?ms)^const \(\n(.*?)^\)", text)
    names = [CONST_LINE.match(line).group(1) for line in blocks[0].splitlines() if CONST_LINE.match(line)]
    errnos = [CONST_LINE.match(line).group(1) for line in blocks[1].splitlines() if CONST_LINE.match(line)]
    signals = [CONST_LINE.match(line).group(1) for line in blocks[2].splitlines() if CONST_LINE.match(line)]

    def table(name: str) -> dict[int, str]:
        body = re.search(r"(?ms)^var " + name + r" = \[\.\.\.\]string\{\n(.*?)^\}", text).group(1)
        return {int(m.group(1)): m.group(2) for m in re.finditer(r"(?m)^\t(\d+):\s*(\".*\"),$", body)}

    return names, errnos, signals, table("errors"), table("signals")


def defined(cc: str, names: list[str], work: str) -> list[str]:
    """The names the headers define, as macros or enumerators, in the order given."""
    include = "".join(f"#include <{header}>\n" for header in HEADERS)
    program = "#define _GNU_SOURCE\n" + include
    path = os.path.join(work, "probe.c")
    remaining = list(dict.fromkeys(names))
    while True:
        with open(path, "w", encoding="utf-8") as probe:
            probe.write(program)
            for index, name in enumerate(remaining):
                probe.write(f"long long probe_{index} = (long long)({name});\n")
        result = subprocess.run(
            [cc, "-c", "-o", os.devnull, "-ferror-limit=0", "-Wno-everything", path],
            capture_output=True,
            text=True,
        )
        if result.returncode == 0:
            return remaining
        missing = set(re.findall(r"use of undeclared identifier '(\w+)'", result.stderr))
        bad_lines = {int(n) for n in re.findall(r"probe\.c:(\d+):\d+: error", result.stderr)}
        first = program.count("\n") + 1
        drop = set(missing)
        for line in bad_lines:
            if line >= first:
                drop.add(remaining[line - first])
        if not drop:
            raise SystemExit("go-tables: probing the headers failed:\n" + result.stderr[-4000:])
        remaining = [name for name in remaining if name not in drop]


def godefs(go: str, cc: str, arch: str, source: str, work: str) -> str:
    environment = {**os.environ, "CC": cc, "GOOS": "linux", "GOARCH": arch, "GOTOOLCHAIN": "local"}
    environment.pop("GOFLAGS", None)
    result = subprocess.run(
        [go, "tool", "cgo", "-godefs", "--", "-D_GNU_SOURCE", source],
        cwd=work,
        env=environment,
        capture_output=True,
        text=True,
    )
    if result.returncode != 0:
        raise SystemExit(f"go-tables: cgo -godefs {os.path.basename(source)} failed for {arch}:\n{result.stderr}")
    return result.stdout


def values(go: str, cc: str, arch: str, names: list[str], work: str) -> dict[str, str]:
    """Each name's value, by cgo -godefs."""
    path = os.path.join(work, "_const.go")
    with open(path, "w", encoding="utf-8") as source:
        source.write("package syscall\n\n/*\n#define _GNU_SOURCE\n")
        source.write("".join(f"#include <{header}>\n" for header in HEADERS))
        source.write('*/\nimport "C"\n\nconst (\n')
        for name in names:
            source.write(f"\t{name} = C.{name}\n")
        source.write(")\n")
    output = godefs(go, cc, arch, path, work)
    result = {}
    for line in output.splitlines():
        m = re.match(r"^\t(\w+)\s*=\s*(\S+)$", line)
        if m:
            result[m.group(1)] = m.group(2)
    return result


def gofmt(go: str, text: str) -> str:
    gofmt_path = os.path.join(os.path.dirname(go), "gofmt")
    return subprocess.run([gofmt_path], input=text, capture_output=True, text=True, check=True).stdout


def write_errors(go_src: str, go: str, cc: str, arch: str, work: str) -> None:
    names, errnos, signals, error_text, signal_text = linux_tables(go_src, arch)
    present = defined(cc, names + errnos + signals, work)
    found = values(go, cc, arch, present, work)

    lines = [
        "// go run tools/go-tables.py in the DesktopOS repository",
        "// Code generated by the command above; DO NOT EDIT.",
        "",
        "package syscall",
        "",
        "const (",
    ]
    lines += [f"\t{name} = {found[name]}" for name in names if name in found]
    lines += [")", "", "// Errors", "const ("]
    lines += [f"\t{name} = Errno({found[name]})" for name in errnos if name in found]
    lines += [")", "", "// Signals", "const ("]
    lines += [f"\t{name} = Signal({found[name]})" for name in signals if name in found]
    lines += [")", ""]

    numbers = {int(found[name], 0) for name in errnos if name in found}
    lines += ["// Error table", "var errors = [...]string{"]
    lines += [f"\t{n}: {error_text[n]}," for n in sorted(numbers) if n in error_text]
    lines += ["}", ""]
    numbers = {int(found[name], 0) for name in signals if name in found}
    lines += ["// Signal table", "var signals = [...]string{"]
    lines += [f"\t{n}: {signal_text[n]}," for n in sorted(numbers) if n in signal_text]
    lines += ["}", ""]

    path = os.path.join(go_src, "src", "syscall", f"zerrors_desktopos_{arch}.go")
    with open(path, "w", encoding="utf-8") as output:
        output.write(gofmt(go, "\n".join(lines)))
    dropped = len(names) + len(errnos) + len(signals) - len(found)
    print(f"{os.path.relpath(path, ROOT)}: {len(found)} constants, {dropped} of Linux's not in the headers")


def write_types(go_src: str, go: str, cc: str, arch: str, work: str) -> None:
    syscall = os.path.join(go_src, "src", "syscall")
    output = godefs(go, cc, arch, os.path.join(syscall, "types_desktopos.go"), work)
    environment = {**os.environ, "GOTOOLCHAIN": "local"}
    environment.pop("GOOS", None)
    environment.pop("GOARCH", None)
    posted = subprocess.run(
        [go, "run", "mkpost.go"], cwd=syscall, input=output, capture_output=True, text=True, env=environment
    )
    if posted.returncode != 0:
        raise SystemExit(f"go-tables: mkpost.go failed:\n{posted.stderr}")
    text = re.sub(
        r"(?m)^// cgo -godefs .*$",
        "// cgo -godefs types_desktopos.go, run by tools/go-tables.py in the DesktopOS repository",
        posted.stdout,
        count=1,
    )
    # Padding the C library's headers name, as fields every program could otherwise reach.
    text = re.sub(r"(?m)^(\t)(?:X__\w*pad\w*|X__unused|Pad_cgo_\d+)(\s)", r"\1_\2", text)
    path = os.path.join(syscall, f"ztypes_desktopos_{arch}.go")
    with open(path, "w", encoding="utf-8") as destination:
        destination.write(text)
    print(os.path.relpath(path, ROOT))


def write_calls(go_src: str, go: str, arch: str) -> None:
    syscall = os.path.join(go_src, "src", "syscall")
    sources = ["syscall_desktopos.go", f"syscall_desktopos_{arch}.go"]
    generated = subprocess.run(
        ["perl", "mksyscall.pl", "-desktopos", "-tags", f"desktopos,{arch}", *sources],
        cwd=syscall,
        capture_output=True,
        text=True,
    )
    if generated.returncode != 0:
        raise SystemExit(f"go-tables: mksyscall.pl failed for {arch}:\n{generated.stderr}")
    path = os.path.join(syscall, f"zsyscall_desktopos_{arch}.go")
    with open(path, "w", encoding="utf-8") as destination:
        destination.write(gofmt(go, generated.stdout))

    environment = {**os.environ, "GOTOOLCHAIN": "local"}
    environment.pop("GOOS", None)
    environment.pop("GOARCH", None)
    subprocess.run([go, "run", "mkasm.go", "desktopos", arch], cwd=syscall, env=environment, check=True)
    print(os.path.relpath(path, ROOT) + " and .s")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--go-src", default=os.path.join(ROOT, "build", "toolchain", "go-src"))
    options = parser.parse_args()

    go = os.path.join(options.go_src, "bin", "go")
    if not os.path.exists(go):
        print(f"{go} is not built; run make.bash there first.", file=sys.stderr)
        return 1
    for arch, sdk_arch in ARCHITECTURES.items():
        cc = os.path.join(ROOT, "out", sdk_arch, "sdk", "bin", "desktop-cc")
        if not os.path.exists(cc):
            print(f"{cc} is missing; export the SDK with: ninja -C build/{sdk_arch} sdk", file=sys.stderr)
            return 1
        with tempfile.TemporaryDirectory(prefix="go-tables.") as work:
            write_types(options.go_src, go, cc, arch, work)
            write_errors(options.go_src, go, cc, arch, work)
        write_calls(options.go_src, go, arch)
    return 0


if __name__ == "__main__":
    sys.exit(main())
