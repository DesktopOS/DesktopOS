# HarfBuzz, compiled as upstream's single-file amalgamation (src/harfbuzz.cc). Its own Unicode
# functions (hb-ucd) supply character properties, and its OpenType shaper does the shaping. Skia's
# text modules give it glyph metrics through font functions of their own, so it needs no FreeType,
# glib, ICU or graphite. See README.md.
harfbuzz_root = src_root / 'external' / 'harfbuzz'

if not fs.exists(harfbuzz_root / 'src' / 'harfbuzz.cc')
  error(
    'The harfbuzz submodule is empty.\n' + 'Populate it with:  git submodule update --init --depth 1 external/harfbuzz',
  )
endif

harfbuzz_include = ['-I' + harfbuzz_root / 'src']

# HAVE_PTHREAD gives hb-mutex its implementation, and HAVE_ATEXIT frees the lazily made defaults at
# exit. Without HAVE_MMAP, hb_blob_create_from_file reads a file rather than mapping it; nothing here
# opens fonts through HarfBuzz. HB_NO_PRAGMA_GCC_DIAGNOSTIC_ERROR keeps upstream's warnings warnings,
# so a newer compiler finding something new does not fail the build.
harfbuzz_flags = harfbuzz_include + [
  '-DHAVE_PTHREAD=1',
  '-DHAVE_ATEXIT=1',
  '-DHB_NO_PRAGMA_GCC_DIAGNOSTIC_ERROR',
  '-fno-exceptions',
  '-fno-rtti',
  '-Wno-unused-parameter',
]

# Hidden by default, with the API (HB_EXTERN) visible, so libharfbuzz.so exports hb_* and none of the
# templates behind them.
harfbuzz_library = static_library(
  'harfbuzz',
  files('../../external/harfbuzz/src/harfbuzz.cc'),
  cpp_args: user_flags + user_include + ['-std=gnu++23', '-O2'] + harfbuzz_flags + [
    '-fvisibility=hidden',
    '-fvisibility-inlines-hidden',
    '-DHB_EXTERN=__attribute__((visibility("default"))) extern',
  ],
  pic: true,
)

# The subsetter, upstream's second amalgamation (src/harfbuzz-subset.cc), built as upstream builds it,
# into a library of its own over libharfbuzz.so. PDFium (ports/pdfium) cuts the fonts it embeds in a
# document it writes down to the glyphs used with it; nothing else here calls it.
harfbuzz_subset_library = static_library(
  'harfbuzz-subset',
  files('../../external/harfbuzz/src/harfbuzz-subset.cc'),
  cpp_args: user_flags + user_include + ['-std=gnu++23', '-O2'] + harfbuzz_flags + [
    '-fvisibility=hidden',
    '-fvisibility-inlines-hidden',
    '-DHB_EXTERN=__attribute__((visibility("default"))) extern',
  ],
  pic: true,
)

# The same for the build machine's tests, against its own C++ library.
harfbuzz_native_library = static_library(
  'harfbuzz-native',
  files('../../external/harfbuzz/src/harfbuzz.cc'),
  cpp_args: ['-std=gnu++20', '-O2'] + harfbuzz_flags,
  native: true,
)

harfbuzz_test = executable(
  'harfbuzz-test',
  files('harfbuzz_test.cpp'),
  link_with: harfbuzz_native_library,
  cpp_args: ['-std=gnu++20', '-DFONT_DIRECTORY="' + src_root / 'fonts' + '/"'] + harfbuzz_include + first_party_warning_flags,
  native: true,
)
test('harfbuzz', harfbuzz_test)
