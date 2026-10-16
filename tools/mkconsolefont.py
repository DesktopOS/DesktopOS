#!/usr/bin/env python3
"""Rasterise one font into the kernel console's 8x16 glyph table.

Run by hand, with the output committed: the kernel needs 1.5 KB of glyphs and should not need a
font engine to build. Provenance is recorded in fonts/README.md, beside the fonts.

    tools/mkconsolefont.py --output kernel/kernel/console_font.cpp

macOS only, since it rasterizes through CoreText rather than carrying a font engine. That is
acceptable for output that is committed and rarely regenerated; use --preview to inspect the result
before committing it."""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

FIRST = 0x20
LAST = 0x7E
WIDTH = 8
HEIGHT = 16

# Chosen by eye against the preview below. 13 points is the largest size keeping Cascadia's advance within eight pixels,
# the baseline leaves four rows for descenders, and the threshold keeps stems one pixel apart in 'm' and 'W' without
# breaking the thin strokes in 'g' and 's'.
SIZE = 13.0
BASELINE = 4.0
THRESHOLD = 150

RASTERISE = r"""
#include <ApplicationServices/ApplicationServices.h>
#include <CoreText/CoreText.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
  const char *path = argv[1];
  int width = atoi(argv[2]);
  int height = atoi(argv[3]);
  int first = atoi(argv[4]);
  int last = atoi(argv[5]);
  double size = atof(argv[6]);
  double baseline = atof(argv[7]);
  int threshold = atoi(argv[8]);

  CFStringRef file = CFStringCreateWithCString(NULL, path, kCFStringEncodingUTF8);
  CFURLRef url = CFURLCreateWithFileSystemPath(NULL, file, kCFURLPOSIXPathStyle, false);
  CFArrayRef descriptors = CTFontManagerCreateFontDescriptorsFromURL(url);
  if (!descriptors || CFArrayGetCount(descriptors) == 0) {
    fprintf(stderr, "no font in %s\n", path);
    return 1;
  }

  CTFontRef font = CTFontCreateWithFontDescriptor(CFArrayGetValueAtIndex(descriptors, 0), size, NULL);
  CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
  unsigned char *pixels = calloc((size_t)width * height, 1);

  for (int code = first; code <= last; ++code) {
    memset(pixels, 0, (size_t)width * height);
    CGContextRef context =
        CGBitmapContextCreate(pixels, width, height, 8, width, gray, kCGImageAlphaNone);
    CGContextSetShouldAntialias(context, true);
    CGContextSetGrayFillColor(context, 1.0, 1.0);

    UniChar character = (UniChar)code;
    CFStringRef text = CFStringCreateWithCharacters(NULL, &character, 1);
    CFStringRef keys[] = {kCTFontAttributeName, kCTForegroundColorFromContextAttributeName};
    CFTypeRef values[] = {font, kCFBooleanTrue};
    CFDictionaryRef attributes =
        CFDictionaryCreate(NULL, (const void **)keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
                           &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef attributed = CFAttributedStringCreate(NULL, text, attributes);
    CTLineRef line = CTLineCreateWithAttributedString(attributed);

    CGContextSetTextPosition(context, 0.0, baseline);
    CTLineDraw(line, context);

    printf("%d", code);
    for (int y = 0; y < height; ++y) {
      unsigned row = 0;
      for (int x = 0; x < width; ++x) {
        /* The buffer's first row is the top of the image, though the origin the text is drawn
           against is the bottom left. */
        if (pixels[(size_t)y * width + x] >= threshold) {
          row |= 1u << (7 - x);
        }
      }
      printf(" %u", row & 0xff);
    }
    printf("\n");

    CFRelease(line);
    CFRelease(attributed);
    CFRelease(attributes);
    CFRelease(text);
    CGContextRelease(context);
  }

  free(pixels);
  return 0;
}
"""


def rasterise(font: str) -> dict[int, list[int]]:
    with tempfile.TemporaryDirectory(prefix="mkconsolefont-") as directory:
        source = os.path.join(directory, "rasterise.c")
        program = os.path.join(directory, "rasterise")
        with open(source, "w", encoding="utf-8") as into:
            into.write(RASTERISE)

        subprocess.run(
            ["clang", "-O1", "-framework", "ApplicationServices", "-framework", "CoreText", "-o", program, source],
            check=True,
        )
        result = subprocess.run(
            [program, font, str(WIDTH), str(HEIGHT), str(FIRST), str(LAST), str(SIZE), str(BASELINE), str(THRESHOLD)],
            capture_output=True,
            check=True,
        )

    glyphs = {}
    for line in result.stdout.decode().splitlines():
        parts = line.split()
        glyphs[int(parts[0])] = [int(value) for value in parts[1:]]

    return glyphs


def preview(glyphs: dict[int, list[int]]) -> None:
    for start in range(FIRST, LAST + 1, 16):
        codes = [code for code in range(start, min(start + 16, LAST + 1))]
        print("".join(f"{chr(code):8}" for code in codes))
        for y in range(HEIGHT):
            print(" ".join("".join("#" if glyphs[c][y] & (1 << (7 - x)) else "." for x in range(WIDTH)) for c in codes))
        print()


def emit(glyphs: dict[int, list[int]], font: str) -> str:
    lines = [
        "/**********************************************************",
        " *   Desktop Operating System",
        " *   Copyright (c) 2019 - Present, Microsoft Corporation,",
        " *   with Reserved Font Name Cascadia Code.",
        " *   SPDX-License-Identifier: OFL-1.1",
        " *",
        " *   Kernel console font",
        " *   Desktop Kernel Core Component",
        " **********************************************************/",
        "#include <kernel/console.h>",
        "",
        f"// Generated by tools/mkconsolefont.py from {os.path.basename(font)}. Do not edit: change the",
        "// generator, run it, and commit what it produced. See fonts/README.md for provenance.",
        "//",
        "// One byte a row, most significant bit leftmost, top row first.",
        "namespace desktop::kernel {",
        "",
        "const uint8_t ConsoleFont[kConsoleGlyphCount][kConsoleGlyphHeight] = {",
    ]

    for code in range(FIRST, LAST + 1):
        rows = ", ".join(f"0x{value:02x}" for value in glyphs[code])
        # The code first, so the character is never last on the line: a comment ending in a backslash would continue
        # onto the next line.
        lines.append(f"    {{{rows}}}, // 0x{code:02x} {chr(code)!r}")

    lines += ["};", "} // namespace desktop::kernel", ""]
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--font", default=os.path.join(ROOT, "fonts", "CascadiaCode-Regular.ttf"))
    parser.add_argument("--output", help="where to write the table (default: print it)")
    parser.add_argument("--preview", action="store_true", help="draw every glyph as text and write nothing")
    options = parser.parse_args()

    if sys.platform != "darwin":
        raise SystemExit("mkconsolefont: this rasterises through CoreText, so it is macOS only.")

    glyphs = rasterise(options.font)
    missing = [code for code in range(FIRST, LAST + 1) if code not in glyphs]
    if missing:
        raise SystemExit(f"mkconsolefont: the font has no glyph for {missing}")

    blank = [code for code in range(FIRST + 1, LAST + 1) if not any(glyphs[code])]
    if blank:
        raise SystemExit(
            "mkconsolefont: these rasterised to nothing, so the size or threshold is wrong: "
            + " ".join(f"{chr(code)!r}" for code in blank)
        )

    if options.preview:
        preview(glyphs)
        return 0

    text = emit(glyphs, options.font)
    if options.output:
        with open(options.output, "w", encoding="utf-8") as into:
            into.write(text)
    else:
        print(text)

    return 0


if __name__ == "__main__":
    sys.exit(main())
