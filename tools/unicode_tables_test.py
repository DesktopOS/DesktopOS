#!/usr/bin/env python3
"""Test the Unicode tables against known characters, and that the encoded three-level tables read
back, through the same lookups mlibc makes, to what they were built from."""

from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path


def load(name: str):
    path = Path(__file__).with_name(name)
    spec = importlib.util.spec_from_file_location(name.removesuffix(".py").replace("-", "_"), path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")

    # Registered before it runs: dataclasses look their module up by name.
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


tables = load("unicode-tables.py")
PPUCD = Path(__file__).parent.parent / "external" / "icu" / "source" / "data" / "unidata" / "ppucd.txt"
database = tables.read_ppucd(PPUCD)


def classes(point: int) -> set[str]:
    return tables.classify(database, point)


class ClassTest(unittest.TestCase):
    def test_ascii_matches_the_c_locale(self) -> None:
        # The C library answers bytes below 0x80 from its own byte table, so the wide tables must
        # agree with it there or iswalpha('A') and isalpha('A') could differ.
        for point in range(0x80):
            character = chr(point)
            found = classes(point)
            self.assertEqual("upper" in found, character.isupper(), hex(point))
            self.assertEqual("lower" in found, character.islower(), hex(point))
            self.assertEqual("alpha" in found, character.isalpha(), hex(point))
            self.assertEqual("digit" in found, character.isdigit(), hex(point))
            self.assertEqual("space" in found, character in " \t\n\v\f\r", hex(point))
            self.assertEqual("blank" in found, character in " \t", hex(point))
            self.assertEqual("print" in found, 0x20 <= point < 0x7F, hex(point))
            self.assertEqual("graph" in found, 0x20 < point < 0x7F, hex(point))
            self.assertEqual("cntrl" in found, point < 0x20 or point == 0x7F, hex(point))
            punct = 0x20 < point < 0x7F and not character.isalnum()
            self.assertEqual("punct" in found, punct, hex(point))

    def test_letters_beyond_ascii(self) -> None:
        self.assertTrue({"lower", "alpha", "alnum", "print", "graph"} <= classes(0xE9))
        self.assertTrue({"upper", "alpha"} <= classes(0xC9))
        self.assertTrue({"alpha", "print"} <= classes(0x4E00))
        self.assertNotIn("punct", classes(0x4E00))

    def test_only_ascii_digits_are_digits(self) -> None:
        # POSIX reserves the class for 0 to 9; other scripts' digits are letters, as in glibc.
        self.assertNotIn("digit", classes(0x0660))
        self.assertTrue({"alpha", "alnum"} <= classes(0x0660))

    def test_spaces(self) -> None:
        self.assertTrue({"space", "blank", "print"} <= classes(0x3000))
        self.assertNotIn("graph", classes(0x3000))
        for point in tables.NO_BREAK_SPACES:
            self.assertNotIn("space", classes(point))
            self.assertIn("print", classes(point))
        self.assertTrue({"space", "cntrl"} <= classes(0x2028))
        self.assertNotIn("print", classes(0x2028))

    def test_what_does_not_print(self) -> None:
        self.assertIn("cntrl", classes(0x85))
        self.assertNotIn("print", classes(0x85))
        self.assertNotIn("print", classes(0x0378))  # unassigned
        self.assertNotIn("print", classes(0xD800))  # a surrogate

    def test_symbols_and_private_use_print(self) -> None:
        # Symbol fonts' icons live in private use; a shell prompt drawing one must not see it
        # escaped as unprintable.
        self.assertTrue({"print", "graph", "punct"} <= classes(0xE0B0))
        self.assertTrue({"print", "graph", "punct"} <= classes(0x1F600))
        self.assertTrue({"print", "graph", "punct"} <= classes(0x0301))


class MappingTest(unittest.TestCase):
    def test_simple_case_mappings(self) -> None:
        self.assertEqual(database.upper[0xE9], 0xC9)
        self.assertEqual(database.lower[0xC9], 0xE9)
        self.assertEqual(database.lower[0x0130], 0x69)
        self.assertEqual(database.lower[0x212A], 0x6B)
        # Sharp s has no single-character uppercase; SS is a full mapping, not a simple one.
        self.assertEqual(database.upper[0xDF], 0xDF)

    def test_folding(self) -> None:
        self.assertEqual(database.folded[0x41], 0x61)
        self.assertEqual(database.folded[0x212A], 0x6B)
        self.assertEqual(database.folded[0x3A3], 0x3C3)
        self.assertEqual(database.folded[0x3C2], 0x3C3)
        self.assertEqual(database.folded[0xDF], 0xDF)


class WidthTest(unittest.TestCase):
    def test_widths(self) -> None:
        expected = {
            0x00: 0,
            0x41: 1,
            0x07: -1,
            0x85: -1,
            0xAD: 1,  # the soft hyphen is drawn
            0x0301: 0,
            0x0600: 1,  # a prepended concatenation mark is drawn
            0x1160: 0,
            0x200B: 0,
            0x200D: 0,
            0x3000: 2,
            0x4E00: 2,
            0xFF21: 2,
            0x1F600: 2,
            0xE0B0: 1,
            0x0378: -1,
            0xD800: -1,
            0x2028: -1,
        }
        for point, columns in expected.items():
            self.assertEqual(tables.width(database, point), columns, hex(point))

    def test_width_follows_printing(self) -> None:
        # Apart from NUL, which takes no columns by convention and does not print.
        for point in range(1, tables.LIMIT, 7):
            self.assertEqual(tables.width(database, point) < 0, "print" not in classes(point), hex(point))

    def test_ranges_cover_every_width(self) -> None:
        ranges = tables.width_ranges(database)
        for (_, last, _), (first, _, _) in zip(ranges, ranges[1:]):
            self.assertLess(last, first)
        found = {}
        for first, last, columns in ranges:
            for point in (first, last):
                found[point] = columns
        for point, columns in found.items():
            self.assertEqual(tables.width(database, point), columns, hex(point))


class FoldingTest(unittest.TestCase):
    def test_matches_case_folding_txt(self) -> None:
        # The common and simple foldings, read from the plain file rather than the preparsed one.
        expected = {}
        path = PPUCD.with_name("CaseFolding.txt")
        for line in path.read_text(encoding="utf-8").splitlines():
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            code, status, mapping, _ = [part.strip() for part in line.split(";")]
            if status in ("C", "S"):
                expected[int(code, 16)] = int(mapping, 16)
        for point in range(tables.LIMIT):
            self.assertEqual(database.folded[point], expected.get(point, point), hex(point))

    def test_runs_fold_every_character(self) -> None:
        runs = tables.folding_runs(database)
        for point in range(tables.LIMIT):
            self.assertEqual(tables.fold_with(runs, point), database.folded[point], hex(point))

    def test_checked_in_header_is_current(self) -> None:
        header = Path(__file__).parent.parent / "user-include" / "text" / "casefold.h"
        self.assertEqual(
            header.read_text(encoding="utf-8"),
            tables.fold_header(database),
            "regenerate user-include/text/casefold.h with tools/unicode-tables.py fold",
        )


class WidthHeaderTest(unittest.TestCase):
    def test_checked_in_header_is_current(self) -> None:
        header = Path(__file__).parent.parent / "user-include" / "text" / "width.h"
        self.assertEqual(
            header.read_text(encoding="utf-8"),
            tables.width_header(database),
            "regenerate user-include/text/width.h with tools/unicode-tables.py width",
        )


class EncodingTest(unittest.TestCase):
    def test_class_tables_read_back(self) -> None:
        values = [point % 3 == 0 or 0x4E00 <= point < 0x9000 for point in range(tables.LIMIT)]
        for bits2, bits3 in [(2, 1), (5, 4), (8, 3)]:
            table = tables.three_level(tables.units_of(values, 5), 5, bits2, bits3)
            for point in range(0, tables.LIMIT, 97):
                self.assertEqual(tables.lookup_class(table, point), values[point], hex(point))

    def test_generated_classes_read_back(self) -> None:
        for name in ("alpha", "print", "upper"):
            values = [name in classes(point) for point in range(tables.LIMIT)]
            table = tables.smallest(values, 5)
            for point in range(0, tables.LIMIT, 13):
                self.assertEqual(tables.lookup_class(table, point), values[point], hex(point))

    def test_mapping_tables_read_back(self) -> None:
        for mapping in (database.upper, database.lower):
            table = tables.smallest(tables.delta(mapping), 0)
            for point in range(0, tables.LIMIT, 11):
                self.assertEqual(tables.lookup_map(table, point), mapping[point], hex(point))
            for point in (0x61, 0xE9, 0xC9, 0x0130, 0x212A, 0x10FFFF):
                self.assertEqual(tables.lookup_map(table, point), mapping[point], hex(point))

    def test_empty_table(self) -> None:
        table = tables.three_level([0] * 64, 5, 3, 2)
        self.assertEqual(table[1], 0)
        self.assertFalse(tables.lookup_class(table, 0x41))


if __name__ == "__main__":
    unittest.main()
