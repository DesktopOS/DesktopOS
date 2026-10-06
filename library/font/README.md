# Font rendering

`libfont.so` maps font files and rasterizes glyph coverage for Skia drawing.
A `Font` owns a mapped file; a `Face` renders it at one size. Changing scale recreates
the face while retaining the file mapping.

`Face::glyph` caches rasterized glyphs in a growing arena for the face's lifetime.
Each glyph contains tightly packed eight-bit coverage: 0 is transparent and 255 is
fully covered. The [drawing library](../drawing/README.md) copies that coverage
into Skia images. The cache has no eviction or size bound.

FreeType is configured in `ports/freetype` and built by `external/meson.build`.
The TrueType interpreter and autohinter are enabled. Read-only font mappings share
file-cache pages across processes; rasterized glyph caches are local to each face.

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

Fonts from either place are mapped, so every process that opens one shares the
file's pages. Nothing guards a user font against its volume being removed or its
file being replaced or deleted while it is open: a process drawing with it may then
fault, which is accepted rather than paid for with a copy in every process.

A user font with a system font's name replaces it for every process that opens it
afterwards, including the compositor and Terminal. A font already open is not
reopened when the user volume attaches or changes; the next appearance change that
names another family reopens it.

The `system.appearance` fonts name a family, which
[`ui::Font::file`](../ui/appearance.cpp) turns into a file name: `Noto Sans` in bold
is `NotoSans-Bold`. Any installed family can be named, including one only on the
user volume. [`ui::openInstalled`](../../user-include/ui/fonts.h) falls back to the
schema's default family when the named one will not open, so text is still drawn
when a family named in settings is not installed.

## Limits

Text is rendered one codepoint at a time, left to right. There is no shaping,
ligature substitution, pair positioning or bidirectional reordering. Glyphs use
grayscale coverage; color fonts and LCD subpixel rendering are unsupported.

Font lookup takes a file name; it does not read families or styles from the fonts
themselves, so a family is only found when its files follow the naming above. Only
`.ttf` files are opened. Skia canvas drawing and CPU storage are described by the
[drawing library](../drawing/README.md).
