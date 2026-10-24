#!/usr/bin/env python3
"""Test the SDK's compiler driver's reading of command lines and the export's rewriting of
include flags, the parts of each that run without a toolchain. The in-tree SDK consumer
(apps/testsuite/sdk) checks the rest by building with them."""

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

    module = importlib.util.module_from_spec(spec)
    # Registered first, since the driver's dataclass looks its module up while being defined.
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


driver = load("desktop-cc.py")
mksdk = load("mksdk.py")


class DriverTest(unittest.TestCase):
    def test_compiling_is_recognized(self) -> None:
        for flag in ["-c", "-E", "-S", "-M", "-MM", "-fsyntax-only"]:
            self.assertTrue(driver.parse([flag, "a.c"]).compile_only, flag)
        self.assertFalse(driver.parse(["a.c", "-o", "a"]).compile_only)

    def test_option_values_are_not_inputs(self) -> None:
        invocation = driver.parse(["-MF", "a.d", "-include", "x.h", "-I", "dir", "-o", "out", "a.o"])
        self.assertEqual(invocation.output, "out")
        self.assertEqual(invocation.link_items, ["a.o"])
        self.assertEqual(invocation.sources, [])

    def test_link_order_is_kept(self) -> None:
        # Sources stand in their place on the command line until compiled, since an archive only
        # resolves what is undefined when the linker reaches it.
        invocation = driver.parse(["first.o", "main.c", "-Lthere", "-l", "thing", "-Wl,--as-needed,-z,now", "last.a"])
        self.assertEqual(invocation.sources, ["main.c"])
        self.assertEqual(
            invocation.link_items,
            ["first.o", None, "-Lthere", "-lthing", "--as-needed", "-z", "now", "last.a"],
        )

    def test_linker_flags_are_translated(self) -> None:
        invocation = driver.parse(["-shared", "-rdynamic", "-u", "symbol", "-Xlinker", "--gc-sections", "a.o"])
        self.assertTrue(invocation.shared)
        self.assertEqual(invocation.link_items, ["--export-dynamic", "--undefined", "symbol", "--gc-sections", "a.o"])

    def test_queries(self) -> None:
        self.assertTrue(driver.parse(["--version"]).query)
        self.assertTrue(driver.parse(["-Wl,--version"]).linker_query)
        verbose = driver.parse(["-v", "a.c"])
        self.assertTrue(verbose.verbose)
        self.assertFalse(verbose.query)

    def test_no_default_libraries(self) -> None:
        self.assertFalse(driver.parse(["-nostdlib", "a.o"]).default_libraries)
        self.assertTrue(driver.parse(["a.o"]).default_libraries)

    def test_run_paths_are_dropped(self) -> None:
        self.assertEqual(
            driver.without_run_paths(["a.o", "-rpath", "/build/x", "--rpath=/y", "-soname", "libz.so"]),
            ["a.o", "-soname", "libz.so"],
        )

    def test_linker_arguments(self) -> None:
        # Inputs reach clang as they are; linker options and their values go through -Xlinker,
        # so a value such as -z's is not taken for an input file.
        invocation = driver.parse(["a.o", "-Lthere", "-lthing", "-Wl,-z,now,--as-needed", "b.a"])
        self.assertEqual(
            driver.linker_arguments(invocation.link_items),
            ["a.o", "-Lthere", "-lthing", "-Xlinker", "-z", "-Xlinker", "now", "-Xlinker", "--as-needed", "b.a"],
        )

    def test_link_flags_reach_clang(self) -> None:
        self.assertEqual(driver.parse(["-nostdlib", "-nostartfiles", "a.o"]).link_flags, ["-nostdlib", "-nostartfiles"])

    def test_soname(self) -> None:
        self.assertTrue(driver.has_soname(["-soname", "libz.so"]))
        self.assertTrue(driver.has_soname(["--soname=libz.so"]))
        self.assertFalse(driver.has_soname(["a.o"]))


class ExportTest(unittest.TestCase):
    def test_package_version(self):
        text = mksdk.package("libpng", "libpng.so", ["zlib"], [], "1.6.59")
        self.assertIn("Version: 1.6.59\n", text)
        self.assertIn("Requires: zlib\n", text)
        self.assertIn("Libs: -L${libdir} -lpng\n", text)

    trees = (("skia/include", "/src/external/skia/include"),)

    def test_include_inside_a_tree(self) -> None:
        self.assertEqual(
            mksdk.rewrite_include("-I/src/external/skia/include/third_party/vulkan", self.trees, {}),
            "-I${includedir}/skia/include/third_party/vulkan",
        )

    def test_include_above_a_tree(self) -> None:
        # Skia's headers are found as "include/core/...", so its root names the tree's parent.
        self.assertEqual(mksdk.rewrite_include("-I/src/external/skia", self.trees, {}), "-I${includedir}/skia")

    def test_defines_pass_through(self) -> None:
        self.assertEqual(mksdk.rewrite_include("-DSK_GRAPHITE", self.trees, {}), "-DSK_GRAPHITE")

    def test_include_of_exported_headers(self) -> None:
        # opus's headers are exported into include/opus, and its package names that directory.
        exported = {"/src/external/opus/include": "opus"}
        self.assertEqual(
            mksdk.rewrite_include("-I/src/external/opus/include", self.trees, exported), "-I${includedir}/opus"
        )

    def test_unexported_include_is_refused(self) -> None:
        with self.assertRaises(SystemExit):
            mksdk.rewrite_include("-I/src/elsewhere", self.trees, {})

    def test_library_flags(self) -> None:
        self.assertEqual(mksdk.library_flag("libui.so"), "-lui")
        self.assertEqual(mksdk.library_flag("libcapnp-keyboard.a"), "-lcapnp-keyboard")


if __name__ == "__main__":
    unittest.main()
