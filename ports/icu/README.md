# ICU port

The source submodule is Chromium's ICU fork, ICU 78.2 (Unicode 17.0), pinned to
`d3c612f4414600bd06a68db89944df130b5bc248`, the revision Chromium's `DEPS` names at the milestone
the pinned [Skia](../skia/README.md) comes from (`chrome/m159`, read from Chromium 159.0.8154.58).
Skia's own `DEPS` is not the pin: Skia moves ICU rarely and lags Chromium (at m149 it still named
ICU 74, Unicode 15.1), while Chromium builds the same Skia against current ICU, and the Unicode
version here sets the tree's grapheme, word and line rules and every generated table. Update it
with Skia, to what Chromium's `DEPS` names for the new milestone. Its license is in [external/icu/LICENSE](../../external/icu/LICENSE) and installed
as `/Desktop/Licenses/icu`. No upstream files are patched. Initialize it with
`git submodule update --init --depth 1 external/icu`.

Its character database (`source/data/unidata/ppucd.txt`) is also where every Unicode table the tree
generates comes from, but for the [emoji picker's](../../apps/shell/emoji.md#the-table), which holds
emoji no newer than it; see [text](../../library/text.md) and
[unicode-tables.py](../../tools/unicode-tables.py).

## The libraries

[meson.build](meson.build) builds ICU's two libraries:

- `/Desktop/Libraries/libicuuc.so`, the common library: character properties, break iteration,
  bidirectional layout and normalization. Its sources are the `icuuc_sources` list of Chromium's
  `sources.gni`, plus upstream's empty data stub, which ICU looks for before it opens a data file.
- `/Desktop/Libraries/libicui18n.so`, the internationalization library: collation, and date, time,
  number and message formatting. Its sources are `sources.gni`'s `icu18n_sources` (so spelled), and
  it links against `libicuuc.so`.

[icu-sources.py](../../tools/icu-sources.py) reads the lists. The flags follow Chromium's
`icu_config` and `icu_code`: ICU's namespace is not opened in its headers, plugins are off, the
default converter is UTF-8 (`U_CHARSET_IS_UTF8`), and only the converters HTML needs are built.
Each library exports ICU's C and C++ API and hides the rest. ICU's symbols carry its major version
(`ucol_open_78`), as upstream renames them.

## Data

The data is Chromium's prebuilt `common/icudtl.dat`, built with the filter `filters/common.json`:
the locales of Chrome's Accept-Languages list with their date, time, number and currency formats
and collation tailorings, break rules and dictionaries, normalization and time zone names, without
legacy converters. The image installs it as `/Desktop/Data/ICU/icudt78l.dat`, the name ICU looks
for, and ICU maps it from the directory `ICU_DATA_DIR` names, `/Desktop/Data/ICU`, so every process
shares its pages. `ICU_DATA` in the environment overrides the directory, as upstream allows. It is
11 MB, where the break-iteration-only `flutter_desktop` package it replaced was 1.8 MB.

## Tests

The build machine gets the same libraries for [icu_test.cpp](icu_test.cpp), run with `ICU_DATA`
naming a copy of the data. It checks that the data opens; grapheme, word and line boundaries,
bidirectional levels and normalization; and dates, times and numbers in American, British, German,
French, Japanese, Swiss and Indian English conventions, an hour cycle chosen by a locale keyword,
and Swedish, case and numeric collation. `useTextLibraries` checks a German number and Swedish
collation with the installed data.
