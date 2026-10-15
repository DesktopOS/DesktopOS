# ICU port

The source submodule is Chromium's ICU fork, ICU 78.2 (Unicode 17.0), pinned to
`3859e64eed5d34544b27fbcab0ac1685ce83df3c`, the revision Chromium's `DEPS` names at the milestone
the pinned [Skia](../skia/README.md) comes from (`chrome/m149`). Skia's own `DEPS` is not the pin:
Skia rarely moves ICU (at m149 it still named ICU 74, Unicode 15.1), while Chromium builds the same
Skia against current ICU, and the Unicode version here sets the tree's grapheme, word and line rules
and every generated table. Update it with Skia, to what Chromium's `DEPS` names for the new
milestone. Its license is in [external/icu/LICENSE](../../external/icu/LICENSE) and installed
as `/Desktop/Licenses/icu`. No upstream files are patched. Initialize it with
`git submodule update --init --depth 1 external/icu`.

Its character database (`source/data/unidata/ppucd.txt`) is also where every Unicode table the tree
generates comes from; see [text](../../library/text.md) and
[unicode-tables.py](../../tools/unicode-tables.py).

## The library

[meson.build](meson.build) builds ICU's common library into `/Desktop/Libraries/libicuuc.so`:
character properties, break iteration, bidirectional layout and normalization. The sources are the
`icuuc_sources` list of Chromium's `sources.gni`, which [icu-sources.py](../../tools/icu-sources.py)
reads, plus upstream's empty data stub, which ICU looks for before it opens a data file. The flags
follow Chromium's `icu_config` and `icu_code`: ICU's namespace is not opened in its headers, plugins
are off, the default converter is UTF-8 (`U_CHARSET_IS_UTF8`), and only the converters HTML needs
are built. The library exports ICU's C and C++ API and hides the rest. The internationalization
library (`libicui18n`: collation, formatting) is not built.

## Data

The data is Chromium's prebuilt `flutter_desktop/icudtl.dat`, built with the filter
`filters/flutter_desktop.json`: break rules and the Burmese, Khmer, Lao and Thai dictionaries, NFKC
normalization and root and English collation, without legacy converters, locale display names,
currencies, units, transliteration or time zones. The image installs it as
`/Desktop/Data/ICU/icudt78l.dat`, the name ICU looks for, and ICU maps it from the directory
`ICU_DATA_DIR` names, `/Desktop/Data/ICU`, so every process shares its pages. `ICU_DATA` in the
environment overrides the directory, as upstream allows.

## Tests

The build machine gets the same library for [icu_test.cpp](icu_test.cpp), run with `ICU_DATA`
naming a copy of the data. It checks that the data opens and grapheme, word and line boundaries,
bidirectional levels and normalization.
