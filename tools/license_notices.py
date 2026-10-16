#!/usr/bin/env python3
"""Collect the license notices in the headers of the files a component is built from.

    license_notices.py --title TITLE --root DIRECTORY --output FILE SOURCE...

A SOURCE that is a directory stands for every file beneath it.

For components that keep each file's copyright and license in the file rather than in one license file naming every
holder, such as the OpenBSD sources, Mesa and libdrm. The result holds each distinct notice once, with the files that
carry it, then every LICENSE, LICENCE or COPYING file in a directory between a listed file and the root, since a header
may defer to one. A file's notice is its first comment, before any code, that mentions a copyright or a license and is
not DesktopOS's own header, so a DesktopOS file holding another project's work names that project's notice after its
own header. Revision tags such as $OpenBSD$ are dropped so that files differing only in them share one entry. A file
with no such comment contributes nothing. See README.md#licenses.
"""

from __future__ import annotations

import argparse
import os
import re
import textwrap
from collections.abc import Iterable

LICENSE_NAMES = ("LICENSE", "LICENSE.txt", "LICENSE.md", "LICENCE", "COPYING")

# The words that make a comment a notice rather than a description of the file.
NOTICE = re.compile(r"copyright|license|licence|permission is hereby granted|public domain", re.I)

# DesktopOS's own header, which LICENSE covers.
OWN_HEADER = re.compile(r"Desktop Operating System\s*\n\s*Copyright \(C\) Andrew Harper")

# CVS and RCS revision tags, which differ in every file.
REVISION = re.compile(r"^\s*\$(OpenBSD|NetBSD|FreeBSD|Id|From|Header)\b.*\$\s*$")

RULE = "=" * 78


def leading_comments(text: str) -> Iterable[str]:
    """The comments before the first line of code, each as the lines inside it."""
    position = 0
    while position < len(text):
        whitespace = re.compile(r"\s*").match(text, position)
        position = whitespace.end()
        if text.startswith("/*", position):
            end = text.find("*/", position + 2)
            if end < 0:
                return
            body = text[position + 2 : end]
            position = end + 2
            # The rest of the opening line, then each line less the column of asterisks.
            first, _, rest = body.partition("\n")
            yield "\n".join([first.strip(), *(re.sub(r"^\s*\*+ ?", "", line) for line in rest.splitlines())])
        elif text.startswith("//", position):
            lines = []
            while text.startswith("//", position):
                end = text.find("\n", position)
                end = len(text) if end < 0 else end
                lines.append(re.sub(r"^/+ ?", "", text[position:end]))
                position = end + 1
                position = re.compile(r"[ \t]*").match(text, position).end()
            yield "\n".join(lines)
        elif text.startswith("#", position):
            # A guard or an include before the notice; a continued line runs on.
            match = re.compile(r"(?:[^\n]*\\\n)*[^\n]*").match(text, position)
            position = match.end()
        else:
            return


def notice(path: str) -> str | None:
    with open(path, encoding="utf-8", errors="replace") as file:
        text = file.read(64 * 1024)
    for comment in leading_comments(text):
        if NOTICE.search(comment) and not OWN_HEADER.search(comment):
            lines = [line.rstrip() for line in comment.splitlines() if not REVISION.match(line)]
            cleaned = re.sub(r"\n{3,}", "\n\n", "\n".join(lines)).strip("\n")
            return textwrap.dedent(cleaned)
    return None


def license_files(path: str, root: str) -> list[str]:
    """The license files in the directories from the file's own up to the root."""
    found = []
    directory = os.path.dirname(os.path.abspath(path))
    while directory == root or directory.startswith(root + os.sep):
        found += [
            os.path.join(directory, name) for name in LICENSE_NAMES if os.path.isfile(os.path.join(directory, name))
        ]
        directory = os.path.dirname(directory)
    return found


def collect(title: str, root: str, sources: Iterable[str]) -> str:
    root = os.path.abspath(root)
    notices: dict[str, list[str]] = {}
    licenses: dict[str, None] = {}
    for source in sorted(set(sources), key=lambda path: os.path.relpath(path, root)):
        found = notice(source)
        if found:
            notices.setdefault(found, []).append(os.path.relpath(source, root))
        for path in license_files(source, root):
            licenses[path] = None

    introduction = (
        "The copyright and license notices of the files built into this system, each with the files that carry it, "
        "and the license files those files' directories hold."
    )
    sections = [f"{title}\n\n{textwrap.fill(introduction, width=78)}"]
    for text, paths in notices.items():
        listing = textwrap.fill(" ".join(paths), width=78, break_long_words=False, break_on_hyphens=False)
        sections.append(f"{RULE}\n{listing}\n\n{text}")
    for path in licenses:
        with open(path, encoding="utf-8", errors="replace") as file:
            sections.append(f"{RULE}\n{os.path.relpath(path, root)}\n\n{file.read().strip()}")
    return "\n\n".join(sections) + "\n"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--title", required=True, help="The component, as the file's first line names it.")
    parser.add_argument("--root", required=True, help="The component's source tree; listed paths are relative to it.")
    parser.add_argument("--output", required=True)
    parser.add_argument("sources", nargs="+")
    arguments = parser.parse_args()
    sources = []
    for source in arguments.sources:
        if os.path.isdir(source):
            sources += [os.path.join(directory, name) for directory, _, names in os.walk(source) for name in names]
        else:
            sources.append(source)
    text = collect(arguments.title, arguments.root, sources)
    with open(arguments.output, "w", encoding="utf-8") as file:
        file.write(text)


if __name__ == "__main__":
    main()
