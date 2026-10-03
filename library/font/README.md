# Font rendering

`libfont.so` opens font files and rasterizes glyph coverage for Skia drawing.
A `Font` owns a file's bytes; a `Face` renders it at one size. Changing scale recreates
the face while retaining the bytes.

`Face::glyph` caches rasterized glyphs in a growing arena for the face's lifetime.
Each glyph contains tightly packed eight-bit coverage: 0 is transparent and 255 is
fully covered. The [drawing library](../drawing/README.md) copies that coverage
into Skia images. The cache has no eviction or size bound.

FreeType is configured in `ports/freetype` and built by `external/meson.build`.
The TrueType interpreter and autohinter are enabled. Rasterized glyph caches are
local to each face.

[face.cpp](face.cpp) contains glyph rasterization and measurement and builds for both
the host and target. [catalog.cpp](catalog.cpp) finds target files. Host font and frame
tests use the installed font assets. See [fonts/README.md](../../fonts/README.md) for
their provenance and licenses.

## Where fonts are found

`Font::open("NotoSans-Bold")` opens `NotoSans-Bold.ttf` from `/User/Fonts` if the
user volume has it, and from `/Desktop/Fonts` otherwise
([layers.h](../../user-include/base/layers.h)). Only a missing file moves on to the
system's; a user file that is there but cannot be read fails the open. A name
containing `/` is refused.

- A system font is mapped. `/Desktop` is sealed, so every process that opens it shares
  the file's pages.
- A user font is copied into the process's own memory. The user volume can be removed,
  which revokes its mappings, and its files can be replaced or deleted; a mapped font
  would then fault a process that is only drawing text. Each process opening a user
  font holds its own copy.

A user font with a system font's name replaces it for every process that opens it
afterwards, including the compositor and Console. A font already open is not
reopened when the user volume attaches or changes; the next appearance change that
names another family reopens it.

The `system.appearance` fonts name a family, which
[`ui::Font::file`](../ui/appearance.cpp) turns into a file name: `Noto Sans` in bold
is `NotoSans-Bold`. Any installed family can be named, including one only on the
user volume. [`ui::openInstalled`](../../user-include/ui/fonts.h) falls back to the
schema's default family when the named one will not open, so text is still drawn
after a user font is removed.

## Limits

Text is rendered one codepoint at a time, left to right. There is no shaping,
ligature substitution, pair positioning or bidirectional reordering. Glyphs use
grayscale coverage; color fonts and LCD subpixel rendering are unsupported.

Font lookup takes a file name; it does not read families or styles from the fonts
themselves, so a family is only found when its files follow the naming above. Only
`.ttf` files are opened. Skia canvas drawing and CPU storage are described by the
[drawing library](../drawing/README.md).
