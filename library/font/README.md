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
the host and target. [catalog.cpp](catalog.cpp) opens target files under
`/Desktop/Fonts`. Host font and frame tests use the installed font assets.
See [fonts/README.md](../../fonts/README.md) for their provenance and licenses.

## Limits

Text is rendered one codepoint at a time, left to right. There is no shaping,
ligature substitution, pair positioning or bidirectional reordering. Glyphs use
grayscale coverage; color fonts and LCD subpixel rendering are unsupported.

Font lookup accepts a filename under `/Desktop/Fonts`; it does not resolve families
or styles. Skia canvas drawing and CPU storage are described by the
[drawing library](../drawing/README.md).
