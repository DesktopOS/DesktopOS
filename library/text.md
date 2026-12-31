# Text and Unicode

The system's one text encoding is UTF-8, and text is shaped and laid out by HarfBuzz and ICU through
Skia's text modules. The decisions come first, then what each part of the system does;
[Remaining](#remaining) lists what is not implemented.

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
- **ICU** (Chromium's fork, at the revision Chromium's `DEPS` names for the pinned Skia's milestone;
  see [its port](../ports/icu/README.md)) supplies grapheme, word and line boundaries,
  bidirectional layout, normalization, collation, and date, time and number formatting. Its data is
  Chromium's, with the locales of Chrome's Accept-Languages list.
- **HarfBuzz**, at the revision Skia's `DEPS` names, shapes text with its built-in Unicode
  functions.
- **Skia's text modules** replace the font library's own rasterization: Skia's FreeType typeface,
  a font manager over the installed fonts, `SkShaper` over
  HarfBuzz, `SkUnicode` over ICU, and `SkParagraph` for layout, fallback, ellipsis and hit
  testing. This brings color glyphs and lets Graphite draw text from its glyph atlas. Glyphs use
  FreeType's light hinting, vertical only, at subpixel positions with unrounded advances
  ([drawing](drawing/README.md#text)). Skia types stay inside clients; service
  protocols carry UTF-8 and nothing of Skia's.
- **Color emoji** come from a COLRv1 font, `Noto Color Emoji`. Other scripts, among them Arabic,
  Hebrew, the Indic scripts, Thai and CJK, come from the Noto fonts listed in
  [fonts](../fonts/README.md), which fallback draws characters the requested font lacks with.
- **File names** must be well-formed UTF-8: creating or renaming to anything else fails with
  `EILSEQ`. Names are stored as given, with no normalization. Comparison folds case by Unicode
  simple case folding (one character to one, so `Straße` and `STRASSE` stay distinct), with ASCII
  taking the existing byte path.
- **The kernel console** stays ASCII. It is for boot debugging and draws `?` for any other byte.
- **Keyboard text** comes from the compositor: it turns keys into UTF-8 under the US layout and
  sends the text with the key event, so clients carry no key maps of their own. Other layouts and
  input methods are out of scope for now.
- **The Terminal draws no ligatures.** It draws each cell's character on its own
  ([screen.cpp](../services/terminal/screen.cpp)), and no setting joins them.

## UTF-8 in the C library

The C locale is UTF-8 ([mlibc-overlay.py](../tools/mlibc-overlay.py)): `nl_langinfo(CODESET)` is
`UTF-8`, `MB_CUR_MAX` is 4, and `mbrtowc` refuses overlong encodings, surrogates and stray bytes
with `EILSEQ`. Every locale's `LC_CTYPE` is the C locale's, so these hold whatever locale is
selected; which names `setlocale` accepts, and what else they select, is in
[locales](locale.md#the-c-library).

The wide classes, `towupper`/`towlower` and `wcwidth` come from the pinned ICU's character database
through [unicode-tables.py](../tools/unicode-tables.py), at build time. The classes follow glibc's
choices where POSIX leaves room: only 0 to 9 are digits, other scripts' digits are letters, the
no-break spaces are not white space, and private use characters print. `wcwidth` is -1 exactly
where `iswprint` is false, 0 for combining marks, most format characters and Hangul medial vowels
and finals, and 2 for East Asian wide and full-width characters, including emoji presented as
emoji. The byte classes behind `isalpha` stay ASCII. `wcwidth` is an X/Open function, declared only
under `_XOPEN_SOURCE` (or `_GNU_SOURCE`), as in glibc.

libc++'s `wchar_t` facets reach the same tables and conversions. Its `std::codecvt<wchar_t, char,
mbstate_t>` converts UTF-8 in every locale, the classic one included, so `std::wcout` and the wide
file streams write and read UTF-8. Its `std::ctype<wchar_t>` in the classic locale classifies and
maps case only for ASCII, as the standard has it; a named locale such as `std::locale("C.UTF-8")`
asks the C library about every character. A `std::wregex` takes its classes from the global locale
when it is made, since libc++'s `assign` drops a locale imbued before it, so `\w` matches only ASCII
letters unless `std::locale::global` has named a locale first.

zsh is built with multibyte support, so its line editor and parameter expansion work on
characters.

## Times in the C library

`strftime`, `strftime_l`, `wcsftime` and `strptime` are the system's own
([timeformat.cpp](base/mlibc/timeformat.cpp)), over the locale's `LC_TIME` names and formats.
They have every conversion POSIX and glibc define, including `%s`, `%u`, `%V`, `%G`, `%g`, `%P`
and `%:z`, glibc's flags (`_`, `-`, `0`, `^`, `#`, `+`) and field widths, and the `E` and `O`
modifiers, which read a locale's era formats where it has them. A conversion they do not know is
copied as written, as glibc does. `strptime` matches names without regard to case, takes full names
or abbreviations for `%a` and `%b`, reads `%z` as `Z`, `±hh`, `±hhmm` or `±hh:mm` into `tm_gmtoff`,
passes over `%Z` without setting anything, and works out the week day, year day, month and day from
whatever else it read, as glibc does. `wcsftime` converts its format to UTF-8 and the result back.

`timeformat-test` (`meson test 'time formats'`) checks each conversion and flag on the build
machine, with the C locale's names and a locale whose names are not ASCII; `useLocales` checks that
the C library, `std::put_time` and toybox's `date` reach it.

## File names

File names are UTF-8. `Directory.create` and `Directory.rename` refuse any other name with
`kIllegalSequence` (`EILSEQ`) on every format; a name a volume written elsewhere already holds can
still be opened, removed and renamed from. Names are stored as given, without normalization, and
compared by Unicode simple case folding ([name.h](../user-include/filesystem/name.h)), whose table
[casefold.h](../user-include/text/casefold.h) is generated from the same database and checked in,
since the Loader and other header-only users cannot reach a generated include directory. Folding is
one character to one, so `Straße` and `STRASSE` stay distinct, and ASCII takes a direct path. The
image writer for sealed volumes folds with the same table. FAT short names, the one legacy encoding
on disk, are decoded from code page 437 and written as ASCII only; see
[storage](../services/storage.md#fat).

[utf8.h](../user-include/text/utf8.h) decodes, validates and encodes UTF-8 for the rest of the tree.

## Shaping and Unicode libraries

[HarfBuzz](../ports/harfbuzz/README.md) is `libharfbuzz.so`, and ICU's common and
internationalization libraries are [`libicuuc.so` and `libicui18n.so`](../ports/icu/README.md),
whose data ICU maps from `/Desktop/Data/ICU`. Both have host builds, which their tests use with the
installed fonts and data.

## Drawing text

`libskia.so` holds Skia's FreeType typeface, `SkShaper`, `SkUnicode` and `SkParagraph`
([Skia port](../ports/skia/README.md#text)), with a font manager over the installed fonts that
reads families from the fonts and falls back by character. [`drawing::Text`](drawing/README.md#text)
draws through them: every label, caption, Terminal cell and demo string is shaped by HarfBuzz with
fallback to other installed fonts. Appearance settings name families as the fonts do.

## The Terminal

[Terminal](../services/terminal.md) cells follow `wcwidth`, as the programs writing to it count:
wide characters take two cells, and combining marks join the character before them.
The [editor control](ui/editor.md#laying-out-text) counts cells the same way through
[width.h](../user-include/text/width.h)'s `text::columns`, which is generated from the same database
and checked in, so its host tests and the system agree.

## Emoji

The Shell's [emoji picker](../apps/shell/emoji.md) types emoji, from a table that holds those of the
pinned ICU's Unicode version.

## Keyboard text

Key events carry the UTF-8 the key types, from the compositor's US keymap
([keyboard text](../services/windows.md#keyboard-text)); the Terminal and the toolkit read it rather
than mapping keys themselves.

## Toolkit text

Labels, captions, menus and fields draw shaped text with fallback through `drawing::Text`, a line at
a time. [`drawing::breaks`](../user-include/drawing/text.h) gives grapheme, word and line
boundaries from ICU: text fields edit by grapheme cluster and Unicode word
([text editing](ui/README.md#text-editing)), `ui::wrapLines` wraps where Unicode's line breaking
allows and breaks a word wider than a line between graphemes, and window captions are cut short between graphemes.

## Remaining

`SkParagraph` is built but not used by the toolkit; multi-line editing and the line order of a
right-to-left paragraph would use it. Other keyboard layouts, dead keys and input methods are not
implemented, nor fonts for CJK, Arabic or Hebrew, which would be installed in `/Desktop/Fonts`
and reached by fallback.
