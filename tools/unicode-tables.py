#!/usr/bin/env python3
"""Generate the tree's Unicode tables from the pinned ICU's character database.

Every table of characters' properties the tree generates comes from one file, ICU's preparsed UCD
(external/icu/source/data/unidata/ppucd.txt), so the C library, file-name comparison and ICU
agree on one Unicode version. See library/text.md.

    unicode-tables.py mlibc <ppucd.txt> <output.h>

writes the C library's wide character classes, case mappings and widths, at build time.

    unicode-tables.py fold <ppucd.txt> user-include/text/casefold.h

writes simple case folding for file-name comparison, and

    unicode-tables.py width <ppucd.txt> user-include/text/width.h

the columns each character takes, which the editor control lays text out by. Header-only users such
as the Loader cannot reach a generated include directory, so these are checked in;
tools/unicode_tables_test.py fails when one no longer matches the database.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass, field
from pathlib import Path

LIMIT = 0x110000

# The no-break spaces. They are spacing characters but not white space for isspace() and the
# blank class, since a no-break space is not a place to split words.
NO_BREAK_SPACES = {0x00A0, 0x2007, 0x202F}

# The order mlibc's C locale gives the classes (_NL_CTYPE_EXTRA_MAP_1 to _12), and so the order
# wctype() numbers them.
CLASSES = [
    "upper",
    "lower",
    "alpha",
    "digit",
    "xdigit",
    "space",
    "print",
    "graph",
    "blank",
    "cntrl",
    "punct",
    "alnum",
]


@dataclass
class Database:
    """The properties these tables need, for every code point."""

    version: str = ""
    category: list[str] = field(default_factory=lambda: ["Cn"] * LIMIT)
    width: list[str] = field(default_factory=lambda: ["N"] * LIMIT)
    alphabetic: list[bool] = field(default_factory=lambda: [False] * LIMIT)
    concatenation: list[bool] = field(default_factory=lambda: [False] * LIMIT)
    upper: list[int] = field(default_factory=lambda: list(range(LIMIT)))
    lower: list[int] = field(default_factory=lambda: list(range(LIMIT)))
    folded: list[int] = field(default_factory=lambda: list(range(LIMIT)))


def parse_range(text: str) -> range:
    first, _, last = text.partition("..")
    return range(int(first, 16), int(last or first, 16) + 1)


def parse_properties(fields: list[str]) -> dict[str, str | bool]:
    """A line's properties: `name=value`, a binary `name` (true) or `-name` (false)."""
    found: dict[str, str | bool] = {}
    for item in fields:
        if not item:
            continue
        name, equals, value = item.partition("=")
        if equals:
            found[name] = value
        elif name.startswith("-"):
            found[name[1:]] = False
        else:
            found[name] = True
    return found


def read_ppucd(path: Path) -> Database:
    """Read the preparsed UCD.

    Its lines inherit: a `block` line's values apply to its whole range over the `defaults`, a
    `cp` line's apply over its block's (or the defaults, outside any block), and an `unassigned`
    line's apply over the defaults. Mappings name a code point in hex, or `<code point>` for the character itself.
    """
    database = Database()
    defaults: dict[str, str | bool] = {}
    block: tuple[range, dict[str, str | bool]] | None = None

    def assign(points: range, values: dict[str, str | bool]) -> None:
        category = values.get("gc", "Cn")
        width = values.get("ea", "N")
        alphabetic = values.get("Alpha", False) is True
        concatenation = values.get("PCM", False) is True
        mappings = []
        for name in ("suc", "slc", "scf"):
            value = values.get(name, "<code point>")
            mappings.append(None if value == "<code point>" else int(str(value), 16))
        upper, lower, folded = mappings
        for point in points:
            database.category[point] = str(category)
            database.width[point] = str(width)
            database.alphabetic[point] = alphabetic
            database.concatenation[point] = concatenation
            database.upper[point] = point if upper is None else upper
            database.lower[point] = point if lower is None else lower
            database.folded[point] = point if folded is None else folded

    with path.open(encoding="utf-8") as lines:
        for line in lines:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            fields = line.split(";")
            kind = fields[0]
            if kind == "ucd":
                database.version = fields[1]
            elif kind == "defaults":
                defaults = parse_properties(fields[2:])
                assign(parse_range(fields[1]), defaults)
            elif kind == "block":
                points = parse_range(fields[1])
                block = (points, {**defaults, **parse_properties(fields[2:])})
                assign(points, block[1])
            elif kind in ("cp", "unassigned"):
                points = parse_range(fields[1])
                inherited = defaults
                if kind == "cp" and block is not None and points.start in block[0]:
                    inherited = block[1]
                assign(points, {**inherited, **parse_properties(fields[2:])})

    if not database.version:
        raise RuntimeError(f"{path} names no Unicode version")
    return database


def classify(database: Database, point: int) -> set[str]:
    """The classes of one code point, following glibc's i18n locale data where POSIX leaves
    room. Private use characters print, so symbol fonts' icons do."""
    category = database.category[point]
    classes = set()

    if database.lower[point] != point or category == "Lu":
        classes.add("upper")
    if database.upper[point] != point or category == "Ll":
        classes.add("lower")
    is_digit = 0x30 <= point <= 0x39
    if is_digit:
        classes.add("digit")
    if is_digit or 0x41 <= point <= 0x46 or 0x61 <= point <= 0x66:
        classes.add("xdigit")
    # Digits of other scripts count as letters, as in glibc, since POSIX reserves the digit class
    # for 0 to 9 and isalnum() should still hold for them.
    if database.alphabetic[point] or (category == "Nd" and not is_digit):
        classes.add("alpha")
    if "alpha" in classes or is_digit:
        classes.add("alnum")

    separator = category in ("Zs", "Zl", "Zp") and point not in NO_BREAK_SPACES
    if point == 0x20 or 0x09 <= point <= 0x0D or separator:
        classes.add("space")
    if point == 0x09 or (category == "Zs" and point not in NO_BREAK_SPACES):
        classes.add("blank")
    if category in ("Cc", "Zl", "Zp"):
        classes.add("cntrl")
    if category not in ("Cc", "Cs", "Cn", "Zl", "Zp"):
        classes.add("print")
        if category != "Zs":
            classes.add("graph")
            if "alnum" not in classes:
                classes.add("punct")
    return classes


def width(database: Database, point: int) -> int:
    """The columns a terminal gives one code point: what wcwidth() answers.

    -1 exactly where iswprint() is false. Zero for combining marks and format characters (except
    the soft hyphen and the prepended concatenation marks, which are drawn), and for the Hangul
    vowels and finals that join the syllable before them. Two for East Asian wide and full-width
    characters, which include the emoji that present as emoji by default.
    """
    if point == 0:
        return 0
    category = database.category[point]
    if category in ("Cc", "Cs", "Cn", "Zl", "Zp"):
        return -1
    if category in ("Mn", "Me") or 0x1160 <= point <= 0x11FF or 0xD7B0 <= point <= 0xD7FF:
        return 0
    if category == "Cf" and point != 0x00AD and not database.concatenation[point]:
        return 0
    if database.width[point] in ("W", "F"):
        return 2
    return 1


def units_of(values: list[int], word_bits: int) -> list[int]:
    """Level-three units: bit sets of 32 code points for a class table (`word_bits` 5), or the
    values themselves for a mapping table (`word_bits` 0)."""
    if not word_bits:
        return list(values)
    words = []
    for start in range(0, len(values), 32):
        word = 0
        for bit, value in enumerate(values[start : start + 32]):
            if value:
                word |= 1 << bit
        words.append(word)
    return words


def three_level(units: list[int], word_bits: int, bits2: int, bits3: int) -> list[int]:
    """glibc's sparse three-level table, as mlibc's wctype_table_lookup and
    wctrans_table_lookup read it.

    A header of five words (the level-one shift, the level-one bound, the level-two shift and the
    level-two and level-three masks), then the level-one entries, then level-two and level-three
    blocks. An entry is the byte offset of the block below it, or zero where every value it covers
    is zero; identical blocks are stored once. `units` come from units_of(): level three holds bit
    sets of 32 code points each in a class table and one value per code point in a mapping table.
    """
    shift2 = word_bits + bits3
    shift1 = shift2 + bits2
    size3 = 1 << bits3
    size2 = 1 << bits2
    last = max((index for index, unit in enumerate(units) if unit), default=-1)
    bound = (last >> (bits2 + bits3)) + 1 if last >= 0 else 0
    units = units + [0] * max(0, (bound << (bits2 + bits3)) - len(units))

    blocks3: dict[tuple[int, ...], int] = {}
    blocks2: dict[tuple[int, ...], int] = {}
    level1: list[int] = []

    # Indices first; offsets once the sizes before each part are known.
    for first in range(bound):
        entries = []
        for second in range(size2):
            start = (first * size2 + second) * size3
            block = tuple(units[start : start + size3])
            if any(block):
                entries.append(blocks3.setdefault(block, len(blocks3)) + 1)
            else:
                entries.append(0)
        key = tuple(entries)
        level1.append(blocks2.setdefault(key, len(blocks2)) + 1 if any(key) else 0)

    base2 = 5 + bound
    base3 = base2 + len(blocks2) * size2
    table = [shift1, bound, shift2, size2 - 1, size3 - 1]
    table += [0 if entry == 0 else 4 * (base2 + (entry - 1) * size2) for entry in level1]
    for entries in blocks2:
        table += [0 if entry == 0 else 4 * (base3 + (entry - 1) * size3) for entry in entries]
    for block in blocks3:
        table += list(block)
    return table


def smallest(values: list[int], word_bits: int) -> list[int]:
    """The smallest three-level table for `values` over a range of block sizes."""
    units = units_of(values, word_bits)
    best: list[int] | None = None
    for bits2 in range(2, 9):
        for bits3 in range(1, 10 - word_bits):
            table = three_level(units, word_bits, bits2, bits3)
            if best is None or len(table) < len(best):
                best = table
    assert best is not None
    return best


def lookup_class(table: list[int], point: int) -> bool:
    """mlibc's wctype_table_lookup, for checking generated tables."""
    index1 = point >> table[0]
    if index1 >= table[1]:
        return False
    lookup1 = table[5 + index1]
    if not lookup1:
        return False
    lookup2 = table[lookup1 // 4 + ((point >> table[2]) & table[3])]
    if not lookup2:
        return False
    word = table[lookup2 // 4 + ((point >> 5) & table[4])]
    return bool((word >> (point & 31)) & 1)


def lookup_map(table: list[int], point: int) -> int:
    """mlibc's wctrans_table_lookup, for checking generated tables."""
    index1 = point >> table[0]
    if index1 >= table[1]:
        return point
    lookup1 = table[5 + index1]
    if not lookup1:
        return point
    lookup2 = table[lookup1 // 4 + ((point >> table[2]) & table[3])]
    if not lookup2:
        return point
    delta = table[lookup2 // 4 + (point & table[4])]
    return (point + delta) & 0xFFFFFFFF


def delta(mapping: list[int]) -> list[int]:
    return [(target - point) & 0xFFFFFFFF for point, target in enumerate(mapping)]


def width_ranges(database: Database) -> list[tuple[int, int, int]]:
    """Runs of code points whose width is not one, in order."""
    ranges: list[tuple[int, int, int]] = []
    for point in range(LIMIT):
        columns = width(database, point)
        if columns == 1:
            continue
        if ranges and ranges[-1][1] == point - 1 and ranges[-1][2] == columns:
            ranges[-1] = (ranges[-1][0], point, columns)
        else:
            ranges.append((point, point, columns))
    return ranges


def array(name: str, values: list[int], kind: str = "uint32_t") -> str:
    lines = [f"inline constexpr {kind} {name}[] = {{"]
    for start in range(0, len(values), 8):
        chunk = values[start : start + 8]
        lines.append("\t" + " ".join(f"0x{value:08x}," for value in chunk))
    lines.append("};")
    return "\n".join(lines)


def write_mlibc(database: Database, output: Path) -> None:
    classes = [classify(database, point) for point in range(LIMIT)]
    parts = [
        f"// Generated by tools/unicode-tables.py from ICU's ppucd.txt, Unicode {database.version}.",
        "// Do not edit. The C locale's wide character classes, case mappings and widths; see",
        "// library/text.md.",
        "#pragma once",
        "#include <stdint.h>",
        "",
        "namespace mlibc::unicode {",
        "",
    ]
    for name in CLASSES:
        table = smallest([name in found for found in classes], 5)
        parts.append(array(f"class_{name}", table))
        parts.append("")
    parts.append(array("map_toupper", smallest(delta(database.upper), 0)))
    parts.append("")
    parts.append(array("map_tolower", smallest(delta(database.lower), 0)))
    parts.append("")
    parts.append("struct width_range {\n\tuint32_t first;\n\tuint32_t last;\n\tint32_t columns;\n};")
    parts.append("")
    parts.append("// Code points whose width is not one, in order.")
    parts.append("inline constexpr width_range widths[] = {")
    for first, last, columns in width_ranges(database):
        parts.append(f"\t{{0x{first:x}, 0x{last:x}, {columns}}},")
    parts.append("};")
    parts.append("")
    parts.append("} // namespace mlibc::unicode")
    output.write_text("\n".join(parts) + "\n", encoding="utf-8")


def folding_runs(database: Database) -> list[tuple[int, int, int, int]]:
    """Simple case folding as runs of (first, count, stride, delta): for i below count,
    first + i * stride folds to itself plus delta. Every other character folds to itself.

    The stride is 1 or 2, since many scripts alternate capital and small letters. A run only grows
    over characters that fold to themselves, so runs never overlap and the last run starting at or
    below a character is the only one that can hold it.
    """
    runs: list[list[int]] = []
    for point in range(0x80, LIMIT):
        delta = database.folded[point] - point
        if not delta:
            continue
        if runs:
            first, count, stride, last_delta = runs[-1]
            last = first + (count - 1) * stride
            if delta == last_delta and count == 1 and point - last in (1, 2):
                runs[-1] = [first, 2, point - last, delta]
                continue
            if delta == last_delta and count > 1 and point - last == stride:
                runs[-1][1] += 1
                continue
        runs.append([point, 1, 1, delta])
    return [(first, count, stride, delta) for first, count, stride, delta in runs]


def fold_with(runs: list[tuple[int, int, int, int]], point: int) -> int:
    """What the generated fold() answers, for checking the runs."""
    if point < 0x80:
        return point + 32 if 0x41 <= point <= 0x5A else point
    low, high = 0, len(runs)
    while low < high:
        middle = (low + high) // 2
        if runs[middle][0] <= point:
            low = middle + 1
        else:
            high = middle
    if not low:
        return point
    first, count, stride, delta = runs[low - 1]
    step, remainder = divmod(point - first, stride)
    return point + delta if not remainder and step < count else point


def write_fold(database: Database, output: Path) -> None:
    output.write_text(fold_header(database), encoding="utf-8")


def fold_header(database: Database) -> str:
    runs = folding_runs(database)
    lines = [
        "/**********************************************************",
        " *   Desktop Operating System",
        " *   Copyright (C) Andrew Harper",
        " *   SPDX-License-Identifier: MIT",
        " *",
        " *   Case folding",
        " **********************************************************/",
        f"// Generated by tools/unicode-tables.py from ICU's ppucd.txt, Unicode {database.version}. Do not",
        "// edit: regenerate with",
        "//   tools/unicode-tables.py fold external/icu/source/data/unidata/ppucd.txt \\",
        "//     user-include/text/casefold.h",
        "#pragma once",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace desktop::text {",
        "namespace folding {",
        "// For i below count, first + i * stride folds to itself plus delta.",
        "struct Run {",
        "  uint32_t first;",
        "  int32_t delta;",
        "  uint16_t count;",
        "  uint16_t stride;",
        "};",
        "",
        "inline constexpr Run kRuns[] = {",
    ]
    for first, count, stride, delta in runs:
        lines.append(f"    {{0x{first:x}, {delta}, {count}, {stride}}},")
    lines += [
        "};",
        "} // namespace folding",
        "",
        "// Unicode simple case folding: the one character `character` matches regardless of case, so",
        "// two strings are equal ignoring case when their folded characters are. One character to one,",
        "// unlike full folding, so sharp s stays distinct from ss and folding never changes how many",
        "// characters a string has.",
        "constexpr char32_t fold(char32_t character) {",
        "  if (character < 0x80) {",
        "    return (character >= 'A' && character <= 'Z') ? character + ('a' - 'A') : character;",
        "  }",
        "",
        "  // The last run starting at or below the character, the only one that can hold it.",
        "  size_t low = 0;",
        "  size_t high = sizeof(folding::kRuns) / sizeof(folding::kRuns[0]);",
        "  while (low < high) {",
        "    auto middle = low + (high - low) / 2;",
        "    if (folding::kRuns[middle].first <= character) {",
        "      low = middle + 1;",
        "    } else {",
        "      high = middle;",
        "    }",
        "  }",
        "  if (!low) {",
        "    return character;",
        "  }",
        "",
        "  const auto &run = folding::kRuns[low - 1];",
        "  auto distance = character - run.first;",
        "  if (distance % run.stride || distance / run.stride >= run.count) {",
        "    return character;",
        "  }",
        "  return static_cast<char32_t>(static_cast<int32_t>(character) + run.delta);",
        "}",
        "} // namespace desktop::text",
    ]
    return "\n".join(lines) + "\n"


def write_width(database: Database, output: Path) -> None:
    output.write_text(width_header(database), encoding="utf-8")


def width_header(database: Database) -> str:
    lines = [
        "/**********************************************************",
        " *   Desktop Operating System",
        " *   Copyright (C) Andrew Harper",
        " *   SPDX-License-Identifier: MIT",
        " *",
        " *   Character widths",
        " **********************************************************/",
        f"// Generated by tools/unicode-tables.py from ICU's ppucd.txt, Unicode {database.version}. Do not",
        "// edit: regenerate with",
        "//   tools/unicode-tables.py width external/icu/source/data/unidata/ppucd.txt \\",
        "//     user-include/text/width.h",
        "#pragma once",
        "#include <cstddef>",
        "#include <cstdint>",
        "",
        "namespace desktop::text {",
        "namespace widths {",
        "// Code points from first to last take `columns`; every other takes one.",
        "struct Range {",
        "  uint32_t first;",
        "  uint32_t last;",
        "  int32_t columns;",
        "};",
        "",
        "inline constexpr Range kRanges[] = {",
    ]
    for first, last, columns in width_ranges(database):
        lines.append(f"    {{0x{first:x}, 0x{last:x}, {columns}}},")
    lines += [
        "};",
        "} // namespace widths",
        "",
        "// The columns a fixed-width font gives `character`, as wcwidth() answers in the system's C",
        "// library, which is generated from the same database: two for East Asian wide and full-width",
        "// characters, emoji presented as emoji among them; none for combining marks, format characters",
        "// and the Hangul vowels and finals that join the syllable before them; -1 for one that does not",
        "// print, such as a control character; and one for the rest.",
        "constexpr int columns(char32_t character) {",
        "  if (character >= 0x20 && character < 0x7f) {",
        "    return 1;",
        "  }",
        "  size_t low = 0;",
        "  size_t high = sizeof(widths::kRanges) / sizeof(widths::kRanges[0]);",
        "  while (low < high) {",
        "    auto middle = low + (high - low) / 2;",
        "    if (widths::kRanges[middle].last < character) {",
        "      low = middle + 1;",
        "    } else {",
        "      high = middle;",
        "    }",
        "  }",
        "  if (low < sizeof(widths::kRanges) / sizeof(widths::kRanges[0]) &&",
        "      widths::kRanges[low].first <= character) {",
        "    return widths::kRanges[low].columns;",
        "  }",
        "  return character < 0x110000 ? 1 : -1;",
        "}",
        "} // namespace desktop::text",
    ]
    return "\n".join(lines) + "\n"


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("kind", choices=["mlibc", "fold", "width"])
    parser.add_argument("ppucd", type=Path)
    parser.add_argument("output", type=Path)
    options = parser.parse_args()

    database = read_ppucd(options.ppucd)
    if options.kind == "mlibc":
        write_mlibc(database, options.output)
    elif options.kind == "fold":
        write_fold(database, options.output)
    elif options.kind == "width":
        write_width(database, options.output)


if __name__ == "__main__":
    main()
