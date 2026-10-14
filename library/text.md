# Text and Unicode

Proposal, agreed 2026-10-14. The system's one text encoding is UTF-8, and text is shaped and laid
out by HarfBuzz and ICU through Skia's text modules. This document records the decisions and the
phases; each phase replaces its section with the resulting contract as it lands.

## Decisions

- **UTF-8 is the only system encoding.** File names, protocol text, settings, the clipboard,
  window titles and the C library's multibyte functions all use it. The C locale itself is UTF-8,
  and `C.UTF-8` and any `*.UTF-8` or `*.utf8` name select the same thing. No locale selects a legacy
  code page. Converting to or from a legacy encoding is fine where a format requires it, such as FAT
  short names, which are code page 437.
- **One Unicode version.** The pinned ICU's character database is the source for every table the
  tree generates: the C library's classification, case mapping and `wcwidth`, and file-name case
  folding. HarfBuzz and CPython carry their own tables, which may be a different version; tests
  must not depend on characters whose properties changed between the two.
- **ICU** (Chromium's fork, at the revision the pinned Skia's `DEPS` names) supplies grapheme, word
  and line boundaries, bidirectional layout, normalization and, later, collation for sorting
  names. Its data is filtered to what those need.
- **HarfBuzz**, at the revision Skia's `DEPS` names, shapes text with its built-in Unicode
  functions.
- **Skia's text modules** replace the font library's own rasterization: Skia's FreeType typeface,
  a font manager over the [font catalog](font/README.md#where-fonts-are-found), `SkShaper` over
  HarfBuzz, `SkUnicode` over ICU, and `SkParagraph` for layout, fallback, ellipsis and hit
  testing. This brings color glyphs and lets Graphite draw text from its glyph atlas. Hinting is
  set to match today's whole-pixel FreeType output. Skia types stay inside clients; service
  protocols carry UTF-8 and nothing of Skia's.
- **Color emoji** come from a COLRv1 font. CJK, Arabic and Hebrew fonts are not installed for now,
  though nothing in the layout path assumes left-to-right Latin.
- **File names** must be well-formed UTF-8: creating or renaming to anything else fails with
  `EILSEQ`. Names are stored as given, with no normalization. Comparison folds case by Unicode
  simple case folding (one character to one, so `Straße` and `STRASSE` stay distinct), with ASCII
  taking the existing byte path.
- **The kernel console** stays ASCII. It is for boot debugging and draws `?` for any other byte.
- **Keyboard text** comes from the compositor: it turns keys into UTF-8 under the US layout and
  sends the text with the key event, so clients stop carrying their own key maps. Other layouts and
  input methods are out of scope for now.
- **Terminal ligatures** are off by default, with a setting to turn them on.

## Phases

1. **The C library speaks UTF-8.** `nl_langinfo(CODESET)` is `UTF-8`, `setlocale` accepts the UTF-8
   names, the wide classification and case functions cover Unicode, `wcwidth` comes from the same
   data, and the default environment sets `LANG=C.UTF-8`. zsh's line editor works on characters.
2. **File names.** FAT short names decode as code page 437 and are written as ASCII only, with any
   other name stored in long records. File systems reject ill-formed names, and
   [name comparison](../user-include/filesystem/name.h) folds Unicode case. The compositor rejects
   ill-formed titles and clipboard text.
3. **HarfBuzz and ICU ports**, as shared libraries with host builds for tests.
4. **Skia's text stack.** Skia's FreeType adapter, a font manager over the catalog, `SkShaper`,
   `SkUnicode` and `SkParagraph` are enabled; `drawing::Text` draws through them and the font
   library is reduced to finding and mapping fonts. A color emoji font is installed.
5. **Toolkit text.** Labels and captions lay out as paragraphs. Text fields accept any UTF-8, and
   move, select and delete by grapheme cluster with Unicode word boundaries.
6. **Terminal.** Cells follow `wcwidth`: wide characters take two cells and combining marks join
   the cell before them. Missing glyphs fall back to other fonts, emoji included.
7. **Keyboard text from the compositor.** Key events carry the text they produce.
