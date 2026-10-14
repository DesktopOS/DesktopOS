# ICU port

The source submodule is Chromium's ICU fork, ICU 74.2 (Unicode 15.1), pinned to
`364118a1d9da24bb5b770ac3d762ac144d6da5a4`, the revision the pinned [Skia](../skia/README.md)'s
`DEPS` names. Its license is in [external/icu/LICENSE](../../external/icu/LICENSE) and installed
as `/Desktop/Licenses/icu`. No upstream files are patched. Initialize it with
`git submodule update --init external/icu`.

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
`/Desktop/Data/ICU/icudt74l.dat`, the name ICU looks for, and ICU maps it from the directory
`ICU_DATA_DIR` names, `/Desktop/Data/ICU`, so every process shares its pages. `ICU_DATA` in the
environment overrides the directory, as upstream allows.

## Tests

The build machine gets the same library for [icu_test.cpp](icu_test.cpp), run with `ICU_DATA`
naming a copy of the data. It checks that the data opens and grapheme, word and line boundaries,
bidirectional levels and normalization.
