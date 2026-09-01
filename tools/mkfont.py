#!/usr/bin/env python3
"""Convert the printable ASCII glyphs in a fixed-width BDF to a C++ font table.

The console needs a glyph the size of a cell, and how big a cell is in pixels
depends on how dense the screen is: 8x16 at a scale of 1.0, 12x24 at 1.5, 16x32
at 2.0. Terminus ships all three, so the size is an argument here rather than a
constant, and each one becomes a table of its own.

Rows are stored left-aligned in a uint16_t whatever the width, so that the
renderer walks them the same way for every size.
"""

import argparse
from pathlib import Path

FIRST_CHARACTER = 0x20
LAST_CHARACTER = 0x7E


class FontError(Exception):
    """An invalid or unsuitable input font."""


def parse_numbers(value: str, field: str, line_number: int) -> tuple[int, ...]:
    try:
        return tuple(int(number) for number in value.split())
    except ValueError as error:
        raise FontError(f"line {line_number}: invalid {field}") from error


def read_font(path: Path, width: int, height: int) -> tuple[dict[int, tuple[str, list[int]]], tuple[int, ...]]:
    # A BDF pads every bitmap row out to whole bytes, leftmost pixel first, so
    # how many hex digits a row has follows from the width and nothing else.
    digits = 2 * ((width + 7) // 8)
    shift = 16 - 4 * digits
    if shift < 0:
        raise FontError(f"a width of {width} does not fit a uint16_t row")

    lines = path.read_text(encoding="ascii").splitlines()
    bounding_box = None
    glyphs: dict[int, tuple[str, list[int]]] = {}
    glyph = None

    for line_number, line in enumerate(lines, 1):
        field, separator, value = line.partition(" ")

        if glyph is None:
            if field == "FONTBOUNDINGBOX" and separator:
                bounding_box = parse_numbers(value, field, line_number)
            elif field == "STARTCHAR" and separator:
                glyph = {
                    "name": value,
                    "encoding": None,
                    "advance": None,
                    "bounding_box": None,
                    "bitmap": [],
                    "reading_bitmap": False,
                    "line": line_number,
                }
            continue

        if glyph["reading_bitmap"] and field != "ENDCHAR":
            try:
                row = int(line, 16)
            except ValueError as error:
                raise FontError(f"line {line_number}: invalid bitmap row") from error
            if len(line) != digits:
                raise FontError(f"line {line_number}: bitmap row is not {digits} hex digits")
            glyph["bitmap"].append(row << shift)
        elif field == "ENCODING" and separator:
            encoding = parse_numbers(value, field, line_number)
            if len(encoding) != 1:
                raise FontError(f"line {line_number}: invalid ENCODING")
            glyph["encoding"] = encoding[0]
        elif field == "DWIDTH" and separator:
            glyph["advance"] = parse_numbers(value, field, line_number)
        elif field == "BBX" and separator:
            glyph["bounding_box"] = parse_numbers(value, field, line_number)
        elif field == "BITMAP":
            glyph["reading_bitmap"] = True
        elif field == "ENDCHAR":
            encoding = glyph["encoding"]
            if encoding is None:
                raise FontError(f"line {glyph['line']}: glyph has no ENCODING")
            if FIRST_CHARACTER <= encoding <= LAST_CHARACTER:
                if encoding in glyphs:
                    raise FontError(f"line {glyph['line']}: duplicate encoding {encoding}")
                if glyph["advance"] != (width, 0):
                    raise FontError(f"line {glyph['line']}: encoding {encoding} has an unexpected DWIDTH")
                if glyph["bounding_box"] != bounding_box:
                    raise FontError(f"line {glyph['line']}: encoding {encoding} has an unexpected BBX")
                if len(glyph["bitmap"]) != height:
                    raise FontError(f"line {glyph['line']}: encoding {encoding} does not have {height} rows")
                glyphs[encoding] = (glyph["name"], glyph["bitmap"])
            glyph = None

    if glyph is not None:
        raise FontError(f"line {glyph['line']}: unterminated glyph")

    if bounding_box is None or bounding_box[:2] != (width, height):
        raise FontError(f"FONTBOUNDINGBOX must begin {width} {height}")

    missing = [encoding for encoding in range(FIRST_CHARACTER, LAST_CHARACTER + 1) if encoding not in glyphs]
    if missing:
        formatted = ", ".join(f"U+{encoding:04X}" for encoding in missing)
        raise FontError(f"font is missing printable ASCII glyphs: {formatted}")

    return glyphs, bounding_box


def generate(glyphs: dict[int, tuple[str, list[int]]], source: str, name: str, width: int, height: int) -> str:
    output = [
        "/**********************************************************",
        " *   Desktop Operating System",
        " *",
        " *   Generated console glyphs",
        " *   Desktop Console",
        " **********************************************************/",
        f"// Generated from Terminus Font 4.49.1 {source} by tools/mkfont.py.",
        "// Copyright (C) 2020 Dimitar Toshkov Zhekov.",
        "// Licensed under the SIL Open Font License 1.1; see external/terminus-font/OFL.TXT.",
        '#include "services/console/font.h"',
        "",
        "namespace desktop::console {",
        "namespace {",
        f"const uint16_t kRows[kFontGlyphs][{height}] = {{",
    ]

    for encoding in range(FIRST_CHARACTER, LAST_CHARACTER + 1):
        glyph_name, rows = glyphs[encoding]
        output.append(f"    {{ // U+{encoding:04X} {glyph_name}")
        for offset in range(0, height, 8):
            values = ", ".join(f"0x{row:04x}" for row in rows[offset : offset + 8])
            output.append(f"        {values},")
        output.append("    },")

    output.extend(
        [
            "};",
            "} // namespace",
            "",
            f"const Font {name} = {{{width}, {height}, &kRows[0][0]}};",
            "} // namespace desktop::console",
            "",
        ]
    )
    return "\n".join(output)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="fixed-width BDF source")
    parser.add_argument("output", type=Path, help="generated C++ source")
    parser.add_argument("--width", type=int, required=True, help="cell width in pixels")
    parser.add_argument("--height", type=int, required=True, help="cell height in pixels")
    parser.add_argument("--name", required=True, help="the Font this defines")
    arguments = parser.parse_args()

    try:
        glyphs, _ = read_font(arguments.input, arguments.width, arguments.height)
    except (FontError, OSError, UnicodeError) as error:
        parser.error(str(error))
    arguments.output.write_text(
        generate(glyphs, arguments.input.name, arguments.name, arguments.width, arguments.height),
        encoding="ascii",
    )


if __name__ == "__main__":
    main()
