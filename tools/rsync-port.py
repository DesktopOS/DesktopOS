#!/usr/bin/env python3
"""Resolve openrsync's upstream sources and generate its DesktopOS build inputs.

    rsync-port.py SOURCE --sources          C files, one per line, less the ones written here
    rsync-port.py SOURCE --notices          every file the program is compiled from, as upstream has
                                            them: the C files, the rewritten ones too, and the headers
    rsync-port.py SOURCE --answers LOCAL --make MAKE --work DIRECTORY OUTPUT...
                                            write config.h, from upstream's configure with every
                                            answer taken from LOCAL, and main.c, flist.c, blocks.c
                                            and uploader.c with DesktopOS's changes

The source list is upstream's OBJS and main.o, from its Makefile. See ports/rsync/README.md.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
from pathlib import Path

# Written by this script rather than compiled from upstream.
REWRITTEN = ("main.c", "flist.c", "blocks.c", "uploader.c")


def sources(root: Path) -> list[Path]:
    text = (root / "Makefile").read_text().replace("\\\n", " ")
    match = re.search(r"^OBJS\s*=(.*)$", text, re.MULTILINE)
    if not match:
        raise SystemExit("rsync-port: upstream's Makefile no longer defines OBJS")
    names = [word.removesuffix(".o") + ".c" for word in match[1].split()] + ["main.c"]
    paths = []
    for name in names:
        if name in REWRITTEN:
            continue
        path = root / name
        if not path.is_file():
            raise SystemExit(f"rsync-port: {path} is missing; initialize external/openrsync")
        paths.append(path)
    return paths


def configure(root: Path, answers: Path, make: Path, work: Path, output: Path) -> None:
    """Runs upstream's configure with every test answered by configure.local, which configure reads
    from its working directory and which takes the place of compiling the test. Upstream's tests
    link against the C library, which is built later in this same build, so they cannot run here.
    An upstream update that adds or drops a test fails here rather than leaving a feature off."""
    script = (root / "configure").read_text()
    tested = {f"HAVE_{name}" for name in re.findall(r"^runtest\s+\S+\s+(\S+)", script, re.MULTILINE)}
    answered = set(re.findall(r"^(HAVE_[A-Z0-9_]+)=[01]$", answers.read_text(), re.MULTILINE))
    if tested != answered:
        missing = ", ".join(sorted(tested - answered)) or "none"
        unused = ", ".join(sorted(answered - tested)) or "none"
        raise SystemExit(f"rsync-port: {answers} answers configure's tests: missing {missing}; unused {unused}")
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    shutil.copyfile(answers, work / "configure.local")
    # Nothing is compiled: `false` names a program for configure to find, and the linker settings it
    # would otherwise probe for are given. It asks make for the default compiler and flags.
    environment = dict(os.environ, PATH=f"{make.parent}{os.pathsep}{os.environ.get('PATH', '')}")
    environment.pop("MAKELEVEL", None)
    result = subprocess.run(
        [
            "sh",
            str((root / "configure").resolve()),
            "CC=false",
            "LINKER_SOFLAG=-shared",
            "LINKER_SONAME=-soname",
            "LINKER_SOSUFFIX=so",
        ],
        cwd=work,
        env=environment,
        capture_output=True,
        text=True,
    )
    if result.returncode != 0:
        raise SystemExit(f"rsync-port: configure failed\n{result.stdout}{result.stderr}")
    shutil.copyfile(work / "config.h", output)


def replace_once(source: str, old: str, new: str, name: str) -> str:
    if source.count(old) != 1:
        raise SystemExit(f"rsync-port: could not find {old!r} exactly once in {name}")
    return source.replace(old, new)


def include_desktop(source: str, name: str) -> str:
    return replace_once(source, '#include "extern.h"\n', '#include "extern.h"\n#include "desktop.h"\n', name)


def rewrite(root: Path, main: Path, flist: Path, blocks: Path, uploader: Path) -> None:
    # There is no fork: the remote shell, or for a local transfer the server, is started by
    # desktop_spawn_server in ports/rsync/desktop.c. It never returns zero, so upstream's child branch
    # after the switch is never taken, and it ends the program itself rather than returning -1.
    source = include_desktop((root / "main.c").read_text(), "main.c")
    main.write_text(
        replace_once(
            source,
            "switch ((child = fork())) {",
            "switch ((child = desktop_spawn_server(&opts, fargs, fds[1]))) {",
            "main.c",
        )
    )

    source = include_desktop((root / "flist.c").read_text(), "flist.c")
    # hash_file_by_path() returns true on success, which upstream took for failure, so --checksum
    # failed every file of a directory being sent with "hash_file_by_path: Success".
    source = replace_once(
        source,
        "\t\t\trc = hash_file_by_path(AT_FDCWD, f->path,\n\t\t\t    f->st.size, f->md);\n\t\t\tif (rc) {\n",
        "\t\t\tif (!hash_file_by_path(AT_FDCWD, f->path,\n\t\t\t    f->st.size, f->md)) {\n",
        "flist.c",
    )
    # A mode here says what anyone may do, 0777 for anything writable; desktop_sent_mode applies
    # the umask, as a file made here would have.
    source = replace_once(
        source,
        "\tf->st.mode = st->st_mode;\n",
        "\tf->st.mode = desktop_sent_mode(st->st_mode);\n",
        "flist.c",
    )
    flist.write_text(source)

    # hash_fast() sums a block's bytes as signed char, as rsync does, but blk_find() rolled the sum
    # forward over plain char, which is unsigned on AArch64. There a block was found only at its old
    # offset, so everything after the first change in a file was sent whole.
    blocks.write_text(
        replace_once(
            (root / "blocks.c").read_text(),
            "\tconst char\t\t*map;\n",
            "\tconst signed char\t*map; /* as hash_fast() reads it */\n",
            "blocks.c",
        )
    )

    # The acknowledgements are tagged messages, which only multiplexed writes carry. A client
    # receiving files writes to the server without multiplexing, so every pull through a remote
    # shell ended in io_write_buf_tagged()'s assertion after writing the files.
    uploader.write_text(
        replace_once(
            (root / "uploader.c").read_text(),
            "\tassert(p->state != UPLOAD_WRITE);\n\tif (p->nextack == p->flsz)\n",
            "\tassert(p->state != UPLOAD_WRITE);\n\tif (p->nextack == p->flsz || !sess->mplex_writes)\n",
            "uploader.c",
        )
    )


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source", type=Path)
    parser.add_argument("--sources", action="store_true")
    parser.add_argument("--notices", action="store_true")
    parser.add_argument("--answers", type=Path)
    parser.add_argument("--make", type=Path)
    parser.add_argument("--work", type=Path)
    parser.add_argument("outputs", nargs="*", type=Path)
    arguments = parser.parse_args()
    if arguments.sources:
        print("\n".join(str(path) for path in sources(arguments.source)))
    elif arguments.notices:
        paths = sources(arguments.source) + [arguments.source / name for name in REWRITTEN]
        paths += sorted(arguments.source.glob("*.h"))
        print("\n".join(str(path) for path in paths))
    elif arguments.answers and arguments.make and arguments.work and len(arguments.outputs) == 5:
        config, *rewritten = arguments.outputs
        configure(arguments.source, arguments.answers, arguments.make, arguments.work, config)
        rewrite(arguments.source, *rewritten)
    else:
        parser.error("expected --sources, --notices, or --answers, --make, --work and the five outputs")


if __name__ == "__main__":
    main()
