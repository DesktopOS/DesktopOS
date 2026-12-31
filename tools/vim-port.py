#!/usr/bin/env python3
"""Generate the source copies Vim is built from, and the runtime files installed with it.

Both leave out what upstream has under a license the system does not take, and stop the build if a
file that says it is under one would be used, as a new version of Vim may bring. See
ports/vim/README.md#what-is-left-out."""

from __future__ import annotations

import argparse
import fnmatch
import re
import shutil
from pathlib import Path

# Upstream's sources that are not built, though its makefile lists them.
LEFT_OUT = {
    "sha256.c": "descends from GPL code; ports/vim/sha256.c takes its place",
    "pty.c": "from the GPL program screen, and used only by the GUI and jobs",
    "auto/pathdef.c": "written by upstream's makefile; ports/vim/pathdef.c takes its place",
}

# Features feature.h turns on that are turned off again.
FEATURES_OFF = {
    "FEAT_CRYPT": "encrypts files, with the hash that is left out and ciphers no longer safe",
    "FEAT_PRINTER": ":hardcopy, which needs the PostScript files in runtime/print",
    "FEAT_POSTSCRIPT": "part of the same",
    "FEAT_FILTERPIPE": "pipes to and from a command, which take a fork; temporary files do without",
}

# The runtime files installed, as patterns in which * also matches a slash.
RUNTIME = [
    "*.vim",
    "doc/*.txt",
    "doc/tags",
    "ftplugin/logtalk.dict",
    "pack/*/doc/*.txt",
    "pack/*/doc/tags",
    "pack/*/LICENSE*",
    "tutor/en/*",
]

# Those of them left out again.
RUNTIME_LEFT_OUT = {
    "plugin/tarPlugin.vim": "GPL",
    "autoload/tar.vim": "the rest of tarPlugin.vim, from the same GPL script",
    "syntax/asciidoc.vim": "GPL",
    "syntax/initng.vim": "GPL",
    "syntax/poke.vim": "GPL",
    "syntax/lace.vim": "its license asks for changes to be sent to its maintainer",
    "spell/*": "some of the word lists are LGPL",
    "doc/version[4-9].txt": "what changed in each version, half the size of the manual",
    "doc/todo.txt": "upstream's plans",
    "doc/*.vim": "upstream's tools",
    "tools/*": "upstream's tools",
    "colors/tools/*": "upstream's tools",
    "syntax/generator/*": "upstream's tools",
    "*/testdir/*": "upstream's tests",
    "lang/*": "menus in other languages",
    "macros/*/*": "demonstrations",
    "pack/dist/opt/termdebug/*": "needs :terminal",
    "pack/dist/opt/editexisting/*": "needs a Vim server",
    "macros/editexisting.vim": "loads the same",
}

# A statement that a file is under the GPL or LGPL, as opposed to a mention of one.
REFUSED = re.compile(
    r"General\s+Public\s+Licen[sc]e|Licen[sc]ed?\b.{0,40}\bL?GPL|\bL?GPL(v?[0-9]|\s+(by|licen[sc]e))|copyleft",
    re.IGNORECASE,
)


def check_license(name: str, text: str) -> None:
    # Only comments: some of the syntax files name licenses among the words they highlight.
    comments = re.findall(r"^\s*[\"#*/].*$", text, re.MULTILINE)
    if found := REFUSED.search("\n".join(comments)):
        raise SystemExit(
            f"vim-port: {name} says “{found[0]}”. The system has no GPL or LGPL code: add it to what"
            " tools/vim-port.py leaves out."
        )


def sources(root: Path) -> list[str]:
    """The names of the files compiled, all of them generated, from upstream's makefile."""
    text = (root / "src/Makefile").read_text(encoding="latin-1")
    listed = re.search(r"^BASIC_SRC = \\\n((?:\t.*\\\n)+)", text, re.MULTILINE)
    if listed is None:
        raise SystemExit("vim-port: src/Makefile no longer defines BASIC_SRC")
    names = re.findall(r"^\t(\S+\.c)", listed[1], re.MULTILINE)
    if missing := LEFT_OUT.keys() - set(names):
        raise SystemExit(f"vim-port: src/Makefile no longer lists {', '.join(sorted(missing))}")
    return [name for name in names if name not in LEFT_OUT]


def replaced(text: str, old: str, new: str, name: str) -> str:
    if text.count(old) != 1:
        raise SystemExit(f"vim-port: {name} no longer has the one place expected of: {old.strip()[:70]}")
    return text.replace(old, new)


def cut(text: str, start: str, end: str, new: str, name: str) -> str:
    """Replaces what is from `start` up to the first `end` after it."""
    if text.count(start) != 1 or end not in text.split(start)[1]:
        raise SystemExit(f"vim-port: {name} no longer has the one place expected of: {start.strip()[:70]}")
    before, after = text.split(start)
    return before + new + after[after.index(end) :]


def patched_features(text: str) -> str:
    for feature in FEATURES_OFF:
        if f"define {feature}\n" not in text:
            raise SystemExit(f"vim-port: feature.h no longer defines {feature}")
    return text + "\n// Added by tools/vim-port.py.\n" + "".join(f"#undef {name}\n" for name in FEATURES_OFF)


def patched_vim(text: str) -> str:
    # Nothing here lets a program stop itself, so Vim is told there is no signal for it: Ctrl-Z and
    # :stop then start a shell, as they do on any system without job control.
    return replaced(
        text,
        "#endif // VIM__H\n",
        "#undef SIGTSTP // added by tools/vim-port.py\n\n#endif // VIM__H\n",
        "vim.h",
    )


def patched_unix(text: str) -> str:
    name = "os_unix.c"
    # The handler for SIGCONT, which is caught still, asks whether Vim stopped itself.
    text = cut(
        text,
        "#if defined(SIGTSTP)\nstatic void sig_tstp SIGPROTOARG;\n",
        "#if defined(SIGINT)\n",
        "static volatile sig_atomic_t in_mch_suspend = FALSE;\n",
        name,
    )
    # The Terminal takes no size from a program, and term.c has the function that asks for one only
    # with a termcap library.
    text = replaced(text, "\tterm_set_winsize((int)Rows, (int)Columns);\n", "", name)
    # The function that expands wildcards where the shell is sh, which zsh run as sh refuses without
    # the semicolon.
    text = replaced(text, 'shift; done }; vimglob >");', 'shift; done; }; vimglob >");', name)
    # Running a command, all of it in ports/vim/shell.c.
    text = cut(
        text,
        "/*\n * Don't use system(), use fork()/exec().\n */\n    static int\nmch_call_shell_fork(",
        "#endif // USE_SYSTEM\n",
        '#include "shell.c"\n\n',
        name,
    )
    # system() of a list: its command is started with the streams the child would have arranged.
    text = cut(
        text,
        "    BLOCK_SIGNALS(&curset);\n# ifdef VMS\n    pid = 0; // VMS does not have fork\n",
        "    close(fd_out[1]);\n\n    // Read output from child.\n",
        "    {\n"
        '\tint fd_in = open(infile != NULL ? (char *)infile : "/dev/null", O_RDONLY);\n'
        "\n"
        "\tpid = desktop_spawn(argv, fd_in, fd_out[1], fd_out[1]);\n"
        "\tif (fd_in >= 0)\n"
        "\t    close(fd_in);\n"
        "    }\n"
        "    if (pid == -1)\n"
        "    {\n"
        "\tclose(fd_out[0]);\n"
        "\tclose(fd_out[1]);\n"
        "\tset_vim_var_nr(VV_SHELL_ERROR, 127L);\n"
        "\tif (ret_len != NULL)\n"
        "\t    *ret_len = 0;\n"
        "\treturn NULL;\n"
        "    }\n"
        "\n",
        name,
    )
    return replaced(
        text,
        "    garray_T\tga;\n    SIGSET_DECL(curset)\n\n    ga_init2(&ga, 1, 4096);",
        "    garray_T\tga;\n\n    ga_init2(&ga, 1, 4096);",
        name,
    )


def patched_term(text: str) -> str:
    name = "term.c"
    text = replaced(
        text,
        '    {(int)KS_CXM,\t"\\033[?1006;1000%?%p1%{1}%=%th%el%;"},\n',
        '#include "capabilities.h"\n',
        name,
    )
    # Without terminfo the capability is only how the mouse begins.
    return replaced(
        text,
        "    OUT_STR(tgoto((char *)T_CXM, 0, on));\n",
        '    OUT_STR(on ? T_CXM : (char_u *)"\\033[?1006;1000l");\n',
        name,
    )


# Copies that differ from upstream's. The rest are copied as they are, so that the vim.h each
# includes is the one beside it, and through that this feature.h and ports/vim/xdiff/xdiff.h.
PATCHES = {
    "feature.h": patched_features,
    "os_unix.c": patched_unix,
    "term.c": patched_term,
    "vim.h": patched_vim,
}


def generate(root: Path, outputs: list[Path]) -> None:
    for output in outputs:
        text = (root / "src" / output.name).read_text(encoding="utf-8")
        check_license(f"src/{output.name}", text)
        if patch := PATCHES.get(output.name):
            text = patch(text)
        output.write_text(text, encoding="utf-8")


def matches(name: str, patterns: list[str]) -> bool:
    return any(fnmatch.fnmatchcase(name, pattern) for pattern in patterns)


def write_runtime(root: Path, output: Path, stamp: Path) -> None:
    runtime = root / "runtime"
    names = [path.relative_to(runtime).as_posix() for path in sorted(runtime.rglob("*")) if path.is_file()]
    for pattern in [*RUNTIME, *RUNTIME_LEFT_OUT]:
        if not matches_any(names, pattern):
            raise SystemExit(f"vim-port: nothing in runtime/ is called {pattern} any more")
    installed = [name for name in names if matches(name, RUNTIME) and not matches(name, list(RUNTIME_LEFT_OUT))]

    # Written whole each time, so nothing left out since the last build stays to be installed.
    shutil.rmtree(output, ignore_errors=True)
    for name in installed:
        content = (runtime / name).read_bytes()
        if name == "doc/tags":
            content = known_tags(content, installed)
        elif not name.startswith("doc/"):
            check_license(f"runtime/{name}", content.decode("utf-8", "replace"))
        target = output / name
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(content)
    stamp.write_text("\n".join(installed) + "\n", encoding="utf-8")


def matches_any(names: list[str], pattern: str) -> bool:
    return any(fnmatch.fnmatchcase(name, pattern) for name in names)


def known_tags(tags: bytes, installed: list[str]) -> bytes:
    """The manual's index without the entries for files that are not installed."""
    files = {name.removeprefix("doc/").encode() for name in installed if name.startswith("doc/")}
    lines = tags.splitlines(keepends=True)
    return b"".join(line for line in lines if line.startswith(b"!") or line.split(b"\t")[1] in files)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="the Vim sources")
    parser.add_argument("--sources", action="store_true", help="print the names of the sources generated")
    parser.add_argument("--runtime", type=Path, help="write the runtime files to this directory")
    parser.add_argument("outputs", nargs="*", type=Path)
    options = parser.parse_args()
    if options.sources:
        print("\n".join(sources(options.root)))
    elif options.runtime:
        if len(options.outputs) != 1:
            parser.error("--runtime needs the stamp it writes")
        write_runtime(options.root, options.runtime, options.outputs[0])
    else:
        generate(options.root, options.outputs)


if __name__ == "__main__":
    main()
