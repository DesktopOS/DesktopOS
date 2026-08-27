#!/usr/bin/env python3
"""Convert the printable ASCII glyphs in a 16x32 BDF to a C++ font table."""

import argparse
from pathlib import Path

FONT_WIDTH = 16
FONT_HEIGHT = 32
FONT_X_OFFSET = 0
FONT_Y_OFFSET = -6
FIRST_CHARACTER = 0x20
LAST_CHARACTER = 0x7E


class FontError(Exception):
    """An invalid or unsuitable input font."""


def parse_numbers(value: str, field: str, line_number: int) -> tuple[int, ...]:
    try:
        return tuple(int(number) for number in value.split())
    except ValueError as error:
        raise FontError(f"line {line_number}: invalid {field}") from error


def read_font(path: Path) -> dict[int, tuple[str, list[int]]]:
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
            if len(line) != 4 or row > 0xFFFF:
                raise FontError(f"line {line_number}: bitmap row is not 16 bits")
            glyph["bitmap"].append(row)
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
                if glyph["advance"] != (FONT_WIDTH, 0):
                    raise FontError(f"line {glyph['line']}: encoding {encoding} has an unexpected DWIDTH")
                expected_box = (FONT_WIDTH, FONT_HEIGHT, FONT_X_OFFSET, FONT_Y_OFFSET)
                if glyph["bounding_box"] != expected_box:
                    raise FontError(f"line {glyph['line']}: encoding {encoding} has an unexpected BBX")
                if len(glyph["bitmap"]) != FONT_HEIGHT:
                    raise FontError(f"line {glyph['line']}: encoding {encoding} does not have 32 rows")
                glyphs[encoding] = (glyph["name"], glyph["bitmap"])
            glyph = None

    if glyph is not None:
        raise FontError(f"line {glyph['line']}: unterminated glyph")

    expected_box = (FONT_WIDTH, FONT_HEIGHT, FONT_X_OFFSET, FONT_Y_OFFSET)
    if bounding_box != expected_box:
        raise FontError(f"FONTBOUNDINGBOX must be {' '.join(map(str, expected_box))}")

    missing = [encoding for encoding in range(FIRST_CHARACTER, LAST_CHARACTER + 1) if encoding not in glyphs]
    if missing:
        formatted = ", ".join(f"U+{encoding:04X}" for encoding in missing)
        raise FontError(f"font is missing printable ASCII glyphs: {formatted}")

    return glyphs


def generate(glyphs: dict[int, tuple[str, list[int]]]) -> str:
    output = [
        "/**********************************************************",
        " *   Desktop Operating System",
        " *",
        " *   Generated console glyphs",
        " *   Desktop Console",
        " **********************************************************/",
        "// Generated from Terminus Font 4.49.1 ter-u32b.bdf by tools/mkfont.py.",
        "// Copyright (C) 2020 Dimitar Toshkov Zhekov.",
        "// Licensed under the SIL Open Font License 1.1; see external/terminus-font/OFL.TXT.",
        '#include "services/console/font.h"',
        "",
        "namespace desktop::console {",
        "const uint16_t kFont[kFontGlyphs][kFontHeight] = {",
    ]

    for encoding in range(FIRST_CHARACTER, LAST_CHARACTER + 1):
        name, rows = glyphs[encoding]
        output.append(f"    {{ // U+{encoding:04X} {name}")
        for offset in range(0, FONT_HEIGHT, 8):
            values = ", ".join(f"0x{row:04x}" for row in rows[offset : offset + 8])
            output.append(f"        {values},")
        output.append("    },")

    output.extend(["};", "} // namespace desktop::console", ""])
    return "\n".join(output)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="16x32 BDF source")
    parser.add_argument("output", type=Path, help="generated C++ source")
    arguments = parser.parse_args()

    try:
        glyphs = read_font(arguments.input)
    except (FontError, OSError, UnicodeError) as error:
        parser.error(str(error))
    arguments.output.write_text(generate(glyphs), encoding="ascii")


if __name__ == "__main__":
    main()
