#!/usr/bin/env python3
"""Focused tests for the parts of the Toybox generator reimplemented in Python."""

from __future__ import annotations

import importlib.util
import tempfile
import unittest
from pathlib import Path


def load_generator():
    path = Path(__file__).with_name("toybox-port.py")
    spec = importlib.util.spec_from_file_location("toybox_port", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


generator = load_generator()


class TagsTest(unittest.TestCase):
    def test_tag_names_keep_upstreams_separator(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            toys = root / "toys" / "posix"
            toys.mkdir(parents=True)
            (toys / "sample.c").write_text(
                'static const char *values[] = TAGGED_ARRAY(CP,\n  {"mode"}, {"timestamps"},\n);\n',
                encoding="latin-1",
            )

            tags = generator.tags_header(root)

        self.assertIn("#define CP_mode", tags)
        self.assertIn("#define _CP_mode", tags)
        self.assertIn("#define CP_timestamps", tags)
        self.assertNotIn("CPmode", tags)


class CommandsTest(unittest.TestCase):
    def test_portable_and_terminal_commands_are_installed(self) -> None:
        root = Path(__file__).parents[1]
        resolved = (root / "ports" / "toybox" / "miniconfig").read_text(encoding="latin-1")
        commands = set(generator.command_names(resolved, root / "external" / "toybox"))

        expected = {
            "cp",
            "mv",
            "install",
            "touch",
            "dd",
            "split",
            "readlink",
            "ln",
            "more",
            "vi",
            "hexedit",
            "mktemp",
            "shuf",
            "pwgen",
            "watch",
            "cpio",
            "timeout",
            "nohup",
            "netcat",
            "nproc",
            "kill",
        }
        self.assertLessEqual(expected, commands)
        # Each has a first-party program of the same name, or cannot work here.
        self.assertTrue({"ps", "mount", "killall", "sh", "less"}.isdisjoint(commands))


if __name__ == "__main__":
    unittest.main()
