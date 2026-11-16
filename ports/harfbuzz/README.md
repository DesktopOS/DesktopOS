# HarfBuzz port

The source submodule is HarfBuzz 13.1.0, pinned to `9cb1fee51069b206effb4736e443b038d230789d`,
the revision the pinned [Skia](../skia/README.md)'s `DEPS` names. Its license is in
[external/harfbuzz/COPYING](../../external/harfbuzz/COPYING) and installed as
`/Desktop/Licenses/harfbuzz`. No upstream files are patched. Initialize it with
`git submodule update --init --depth 1 external/harfbuzz`.

[meson.build](meson.build) compiles upstream's single-file amalgamation, `src/harfbuzz.cc`, into
`/Desktop/Libraries/libharfbuzz.so`, which exports the `hb_*` API and hides everything else. It
uses HarfBuzz's own Unicode functions and OpenType shaper, with no FreeType, glib, ICU, graphite or
platform shapers: Skia's text modules supply glyph metrics through font functions of their own, so
nothing else is needed. Threads use mlibc's pthreads. Without `HAVE_MMAP`,
`hb_blob_create_from_file` reads a file rather than mapping it.

The subsetter, upstream's second amalgamation, `src/harfbuzz-subset.cc`, is built the same way into
`/Desktop/Libraries/libharfbuzz-subset.so` over `libharfbuzz.so`, as upstream builds it.
[PDFium](../pdfium/README.md) calls it to cut a font it embeds in a document it writes down to the
glyphs used; nothing else here does.

The build machine gets the same library for [harfbuzz_test.cpp](harfbuzz_test.cpp), which shapes
with the installed fonts. It checks kerning and the `ffi` ligature, and that each glyph's cluster is
the byte offset in the UTF-8 it came from, a combining mark sharing its letter's.

HarfBuzz carries its own Unicode tables, which may be a different version from the one the rest of
the system uses; see [text](../../library/text.md).
