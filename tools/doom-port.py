#!/usr/bin/env python3
"""Select DoomGeneric's C sources and generate the DesktopOS source overlays."""

from __future__ import annotations

import argparse
import pathlib
import re

OVERLAYS = ("i_system", "m_config", "d_iwad")


def replace_once(source: str, old: str, new: str) -> str:
    if source.count(old) != 1:
        raise ValueError(f"DoomGeneric overlay anchor is missing or ambiguous: {old!r}")
    return source.replace(old, new, 1)


def overlay(root: pathlib.Path, name: str) -> str:
    source = (root / f"{name}.c").read_text()
    if name == "i_system":
        source = replace_once(source, '#include "doomtype.h"', '#include "doomtype.h"\n#include "desktop.h"')
        source = replace_once(source, "#if ORIGCODE\n    SDL_Quit();\n\n    exit(0);\n#endif", "    exit(0);")
        start = source.index(
            "#if !defined(_WIN32) && !defined(__MACOSX__) && !defined(__DJGPP__)\n#define ZENITY_BINARY"
        )
        end = source.index("// I_Error", start)
        # Remove the Unix GUI helper together with its section separator. Errors go to the
        # inherited streams and Logger; no shell process or foreign GUI toolkit is involved.
        source = source[:start] + "//\n" + source[end:]
        source = replace_once(source, "    boolean exit_gui_popup;\n", "")
        start = source.index('    exit_gui_popup = !M_ParmExists("-nogui");')
        end = source.index("    // abort();", start)
        source = source[:start] + "    DG_ReportError(msgbuf);\n\n" + source[end:]
    elif name == "m_config":
        for function in ("SaveDefaultCollection", "LoadDefaultCollection"):
            start = source.index(f"static void {function}(")
            end = source.index("\n}\n", start) + 3
            body = replace_once(source[start:end], "#if ORIGCODE\n", "")
            body = replace_once(body, "#endif\n", "")
            source = source[:start] + body + source[end:]
        source = replace_once(
            source,
            "    char *result = (char *)malloc(2);\n    result[0] = '.';\n    result[1] = '\\0';\n\n    return result;",
            '    const char *home = getenv("HOME");\n'
            '    return M_StringJoin(home && *home ? home : "/Home", "/Doom/", NULL);',
        )
        start = source.index("char *M_GetSaveGameDir(char *iwadname)")
        source = (
            source[:start]
            + """// Keep different base games' save slots in separate directories.
char *M_GetSaveGameDir(char *iwadname)
{
    char *top = M_StringJoin(configdir, "savegames/", NULL);
    char *directory;
    M_MakeDirectory(top);
    directory = M_StringJoin(top, iwadname, "/", NULL);
    M_MakeDirectory(directory);
    free(top);
    return directory;
}
"""
        )
    elif name == "d_iwad":
        source = replace_once(
            source,
            "    AddIWADDir (FILES_DIR);",
            """    const char *home = getenv("HOME");
    const char *directory = getenv("DOOMWADDIR");
    AddIWADDir(".");
    if (directory && *directory)
        AddIWADDir(directory);
    AddIWADDir(M_StringJoin(home && *home ? home : "/Home", "/Doom", NULL));""",
        )
    return source


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=pathlib.Path)
    parser.add_argument("outputs", nargs="*", type=pathlib.Path)
    parser.add_argument("--sources", action="store_true")
    args = parser.parse_args()
    if args.sources:
        makefile = (args.root / "Makefile").read_text()
        match = re.search(r"^SRC_DOOM\s*=\s*(.+)$", makefile, re.MULTILINE)
        if not match:
            raise ValueError("DoomGeneric Makefile has no SRC_DOOM list")
        for obj in match.group(1).split():
            name = pathlib.Path(obj).stem
            if name not in OVERLAYS and name != "doomgeneric_xlib":
                print(args.root / f"{name}.c")
    else:
        if len(args.outputs) != len(OVERLAYS):
            parser.error("expected output paths for i_system, m_config and d_iwad")
        for name, output in zip(OVERLAYS, args.outputs, strict=True):
            output.write_text(overlay(args.root, name))


if __name__ == "__main__":
    main()
