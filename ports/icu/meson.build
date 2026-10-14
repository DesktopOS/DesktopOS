# ICU's common library (libicuuc): character properties, break iteration, bidirectional layout and
# normalization, which Skia's SkUnicode reads. Chromium's ICU fork, at the revision Chromium's DEPS
# names for the pinned Skia's milestone, with its sources read from sources.gni. The data is
# Chromium's prebuilt flutter_desktop/icudtl.dat, installed as /Desktop/Data/ICU/icudt<version>l.dat
# and mapped by ICU itself. See README.md and library/text.md.
icu_root = src_root / 'external' / 'icu'
icu_version = '78'

# The data package's name carries the major version, so a submodule update that moves it must move
# icu_version too.
if not fs.read(icu_root / 'source' / 'common' / 'unicode' / 'uvernum.h').contains(
  '#define U_ICU_VERSION_MAJOR_NUM ' + icu_version + '\n',
)
  error('ports/icu/meson.build names ICU ' + icu_version + ', which is not the submodule\'s version.')
endif

icu_common_sources = files(
  run_command(
    find_program('python3'),
    files('../../tools/icu-sources.py'),
    icu_root,
    'icuuc_sources',
    check: true,
  ).stdout().strip().split('\n'),
)

# The empty data entry point ICU looks for before it opens a data file. Upstream builds it as its
# own library; with nothing else in it, it belongs with the code.
icu_common_sources += files('../../external/icu/source/stubdata/stubdata.cpp')

icu_data = files('../../external/icu/flutter_desktop/icudtl.dat')
icu_data_name = 'icudt' + icu_version + 'l.dat'

# What any user of the headers needs: ICU's namespace stays unopened and plugins stay off, as in
# Chromium's icu_config.
icu_public_flags = [
  '-I' + icu_root / 'source' / 'common',
  '-DU_USING_ICU_NAMESPACE=0',
  '-DU_ENABLE_DYLOAD=0',
]

# Compiling ICU itself, from Chromium's icu_code: text is UTF-8 everywhere, so the default converter
# is UTF-8 and only the converters HTML needs are built (no legacy code pages are reachable without
# their data, which the filter leaves out anyway).
icu_code_flags = icu_public_flags + [
  '-DU_COMMON_IMPLEMENTATION',
  '-DHAVE_DLOPEN=0',
  '-DUCONFIG_ONLY_HTML_CONVERSION=1',
  '-DU_CHARSET_IS_UTF8=1',
  '-DU_ENABLE_TRACING=0',
  '-Wno-parentheses',
  '-Wno-unused-function',
  '-Wno-unused-variable',
  '-Wno-ambiguous-reversed-operator',
  '-Wno-deprecated-declarations',
]

# U_COMMON_IMPLEMENTATION makes U_COMMON_API visible, so with hidden visibility otherwise the
# library exports the C and C++ API and nothing internal.
icu_common_library = static_library(
  'icuuc',
  icu_common_sources,
  cpp_args: user_flags + user_include + user_cxx_flags + ['-O2'] + icu_code_flags + [
    '-fvisibility=hidden',
    '-fvisibility-inlines-hidden',
    '-DICU_DATA_DIR="/Desktop/Data/ICU"',
  ],
  pic: true,
)

# The same for the build machine's tests, which set ICU_DATA to a directory holding the data under
# its package name (icu_data_directory).
icu_common_native_library = static_library(
  'icuuc-native',
  icu_common_sources,
  cpp_args: ['-std=gnu++20', '-O2'] + icu_code_flags + ['-DU_STATIC_IMPLEMENTATION'],
  native: true,
)

icu_data_copy = configure_file(input: icu_data, output: icu_data_name, copy: true)
icu_data_directory = meson.current_build_dir()

icu_test = executable(
  'icu-test',
  files('icu_test.cpp'),
  link_with: icu_common_native_library,
  cpp_args: ['-std=gnu++20'] + icu_public_flags + ['-DU_STATIC_IMPLEMENTATION'] + first_party_warning_flags,
  native: true,
)
test('icu', icu_test, env: {'ICU_DATA': icu_data_directory})
