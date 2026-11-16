#!/usr/bin/env python3
"""Print the C and C++ sources of the PDFium targets the system builds, as the pinned checkout's BUILD.gn files
list them, for ports/pdfium/meson.build.

This reads GN only as far as PDFium's own build files use it: targets whose `sources` are set, added to and taken
from, inside `if` and `else` blocks whose conditions are made of the variables below, `defined()`, `!`, `&&`, `||`,
`==` and `!=`. Every other statement is skipped. A condition naming a variable not listed here stops it, so a new
build option upstream is a decision for the port rather than a guess. See ports/pdfium/README.md."""

import argparse
import os
import re
import sys

# How the system builds PDFium: AGG drawing, no JavaScript engine, no XFA forms, no Skia, no Rust decoders, no
# PartitionAlloc, no libyuv (its pixel conversions in plain C++), and the system's FreeType, libjpeg-turbo, libpng and
# zlib, with PDFium's own lcms2 and OpenJPEG.
# Linux's platform layer is the one that finds fonts in folders, which `FPDF_InitLibraryWithConfig` names.
VARIABLES = {
    "is_win": False,
    "is_mac": False,
    "is_ios": False,
    "is_apple": False,
    "is_android": False,
    "is_chromeos": False,
    "is_fuchsia": False,
    "is_linux": True,
    "is_posix": True,
    "is_clang": True,
    "is_debug": False,
    "is_component_build": False,
    "build_with_chromium": False,
    "clang_use_chrome_plugins": False,
    "enable_paint_preview": False,
    "use_glib": False,
    "use_libjpeg_turbo": True,
    "current_cpu": "",
    "current_toolchain": "",
    "default_toolchain": "",
    "pdf_bundle_freetype": False,
    "pdf_enable_freetype": True,
    "pdf_enable_brotli": False,
    "pdf_enable_click_logging": False,
    "pdf_enable_fontations": False,
    "pdf_enable_rust_bmp": False,
    "pdf_enable_rust_jpeg": False,
    "pdf_enable_rust_png": False,
    "pdf_enable_v8": False,
    "pdf_enable_xfa": False,
    "pdf_enable_xfa_bmp": False,
    "pdf_enable_xfa_gif": False,
    "pdf_enable_xfa_png": False,
    "pdf_enable_xfa_tiff": False,
    "pdf_is_complete_lib": False,
    "pdf_is_standalone": False,
    "pdf_skia_font_manager_target": "",
    "pdf_use_agg": True,
    "pdf_use_libyuv": False,
    "pdf_use_partition_alloc": False,
    "pdf_use_skia": False,
    "use_system_freetype": True,
    "use_system_harfbuzz": True,
    "use_system_lcms2": False,
    "use_system_libjpeg": True,
    "use_system_libopenjpeg2": False,
    "use_system_libpng": True,
    "use_system_libtiff": False,
    "use_system_zlib": True,
}

TOKEN = re.compile(
    r"""\s+|\#[^\n]*|(?P<string>"(?:\\.|[^"\\])*")|(?P<number>-?\d+)|(?P<name>[A-Za-z_][A-Za-z0-9_.]*)
    |(?P<operator>==|!=|&&|\|\||\+=|-=|[=!(){}\[\],])""",
    re.VERBOSE,
)


class Unsupported(Exception):
    pass


def tokens(text, path):
    out = []
    at = 0
    while at < len(text):
        match = TOKEN.match(text, at)
        if not match:
            raise Unsupported(f"{path}: cannot read {text[at : at + 20]!r}")
        at = match.end()
        for kind in ("string", "number", "name", "operator"):
            if match.group(kind) is not None:
                out.append((kind, match.group(kind)))
    return out


class Reader:
    """Walks one BUILD.gn file's statements, collecting each target's sources."""

    def __init__(self, items, path):
        self.items = items
        self.at = 0
        self.path = path
        self.targets = {}

    def peek(self, offset=0):
        index = self.at + offset
        return self.items[index] if index < len(self.items) else (None, None)

    def take(self, value=None):
        item = self.peek()
        if value is not None and item[1] != value:
            raise Unsupported(f"{self.path}: expected {value!r}, found {item[1]!r}")
        self.at += 1
        return item

    # Expressions: what conditions and assignments use.
    def primary(self, scope):
        kind, value = self.take()
        if value == "(":
            result = self.expression(scope)
            self.take(")")
            return result
        if value == "!":
            return not self.primary(scope)
        if value == "[":
            values = []
            while self.peek()[1] != "]":
                values.append(self.expression(scope))
                if self.peek()[1] == ",":
                    self.take()
            self.take("]")
            return values
        if kind == "string":
            return value[1:-1]
        if kind == "number":
            return int(value)
        if kind == "name":
            if value in ("true", "false"):
                return value == "true"
            if value == "defined" and self.peek()[1] == "(":
                self.take("(")
                _, name = self.take()
                self.take(")")
                return name in VARIABLES or name in scope
            if value in scope:
                return scope[value]
            if value in VARIABLES:
                return VARIABLES[value]
            raise Unsupported(f"{self.path}: unknown variable {value}")
        raise Unsupported(f"{self.path}: unexpected {value!r}")

    def comparison(self, scope):
        left = self.primary(scope)
        while self.peek()[1] in ("==", "!="):
            operator = self.take()[1]
            right = self.primary(scope)
            left = (left == right) if operator == "==" else (left != right)
        return left

    def conjunction(self, scope):
        left = self.comparison(scope)
        while self.peek()[1] == "&&":
            self.take()
            right = self.comparison(scope)
            left = bool(left) and bool(right)
        return left

    def expression(self, scope):
        left = self.conjunction(scope)
        while self.peek()[1] == "||":
            self.take()
            right = self.conjunction(scope)
            left = bool(left) or bool(right)
        return left

    def skip_expression(self):
        depth = 0
        while True:
            kind, value = self.peek()
            if value is None:
                return
            if value in ("(", "[", "{"):
                depth += 1
            elif value in (")", "]", "}"):
                if depth == 0:
                    return
                depth -= 1
            elif depth == 0 and kind == "name" and self.peek(1)[1] in ("=", "+=", "-=", "("):
                return
            self.take()

    def skip_block(self):
        self.take("{")
        depth = 1
        while depth:
            value = self.take()[1]
            if value == "{":
                depth += 1
            elif value == "}":
                depth -= 1

    # Statements.
    def block(self, sources, scope, taken):
        """Reads statements until the closing brace (or the end of the file). `sources` is the target's list being
        built, or None outside one; `taken` says whether this block's statements count."""
        while True:
            kind, value = self.peek()
            if value is None or value == "}":
                return
            if kind != "name":
                raise Unsupported(f"{self.path}: unexpected {value!r}")
            following = self.peek(1)[1]
            if value == "if":
                self.condition(sources, scope, taken)
            elif following in ("=", "+=", "-="):
                self.take()
                operator = self.take()[1]
                if value == "sources" and sources is not None and taken:
                    listed = self.expression(scope)
                    if operator == "=":
                        sources[:] = listed
                    elif operator == "+=":
                        sources.extend(listed)
                    else:
                        for name in listed:
                            if name in sources:
                                sources.remove(name)
                elif sources is None and taken and self.peek()[0] in ("string", "number"):
                    # A file-level variable a condition may name, such as the template variables.
                    scope[value] = self.expression(scope)
                else:
                    self.skip_expression()
            elif following == "(":
                self.call(sources, scope, taken)
            else:
                raise Unsupported(f"{self.path}: cannot read the statement at {value!r}")

    def call(self, sources, scope, taken):
        _, function = self.take()
        self.take("(")
        arguments = []
        while self.peek()[1] != ")":
            kind, _ = self.peek()
            if kind == "string" and self.peek(1)[1] in (",", ")"):
                arguments.append(self.take()[1][1:-1])
            else:
                self.skip_expression()
            if self.peek()[1] == ",":
                self.take()
        self.take(")")
        if self.peek()[1] != "{":
            return
        if function in ("source_set", "static_library", "component", "group") and sources is None and arguments:
            listed = []
            self.take("{")
            self.block(listed, dict(scope), taken)
            self.take("}")
            if taken:
                self.targets[arguments[0]] = listed
        else:
            self.skip_block()

    def condition(self, sources, scope, taken):
        self.take("if")
        self.take("(")
        holds = bool(self.expression(scope))
        self.take(")")
        self.take("{")
        self.block(sources, scope, taken and holds)
        self.take("}")
        if self.peek()[1] == "else":
            self.take()
            if self.peek()[1] == "if":
                self.condition(sources, scope, taken and not holds)
            else:
                self.take("{")
                self.block(sources, scope, taken and not holds)
                self.take("}")


def targets_of(root, build_file):
    path = os.path.join(root, build_file)
    with open(path, encoding="utf-8") as file:
        reader = Reader(tokens(file.read(), path), path)
    reader.block(None, {}, True)
    return reader.targets


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", help="the PDFium checkout")
    parser.add_argument("targets", nargs="+", help="BUILD.gn directory and target, as core/fxcrt:fxcrt")
    arguments = parser.parse_args()
    files = []
    for target in arguments.targets:
        directory, name = target.split(":")
        found = targets_of(arguments.root, os.path.join(directory, "BUILD.gn"))
        if name not in found:
            raise SystemExit(f"{target}: no such target among {sorted(found)}")
        for source in found[name]:
            if not source.endswith((".c", ".cc", ".cpp")):
                continue
            path = os.path.normpath(os.path.join(arguments.root, directory, source))
            if not os.path.isfile(path):
                raise SystemExit(f"{target}: {source} is not in the checkout")
            files.append(path)
    print("\n".join(files))


if __name__ == "__main__":
    try:
        main()
    except Unsupported as error:
        sys.exit(f"pdfium-sources.py: {error}")
