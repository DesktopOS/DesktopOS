# Regional conventions over ICU (ports/icu): liblocale.so, the system.region schema, the C library's
# locale archive, and the tool that makes the last two from ICU's data on the build machine. See
# library/locale.md.

locale_data = executable(
  'locale-data',
  files('generate.cpp'),
  native: true,
  link_with: [icu_i18n_native_library, icu_common_native_library],
  cpp_args: ['-std=gnu++20'] + icu_public_flags + ['-DU_STATIC_IMPLEMENTATION'] + first_party_warning_flags,
)

region_locales = custom_target(
  'region-locales.txt',
  output: 'region-locales.txt',
  command: [locale_data, 'locales'],
  capture: true,
  env: {'ICU_DATA': icu_data_directory},
  depend_files: icu_data,
)

# The schema with every locale the data has; settings_schemas installs it as system.region.
region_schema = custom_target(
  'region.json',
  output: 'region.json',
  input: [files('region.json'), region_locales],
  command: [find_program('python3'), files('../../tools/region-schema.py'), '@INPUT0@', '@INPUT1@', '@OUTPUT@'],
)

# The C library's locales, in glibc's archive format, installed as
# /Desktop/Data/Locales/locale-archive.
locale_archive = custom_target(
  'locale-archive',
  output: 'locale-archive',
  command: [locale_data, 'archive', '@OUTPUT@'],
  env: {'ICU_DATA': icu_data_directory},
  depend_files: icu_data,
)

# The generated schema, checked as settings-test checks those in the tree.
test('region settings', settings_test, args: [region_schema])

locale_library_flags = user_flags + user_visibility_flags + user_type_visibility_flags + user_include + boost_include + icu_public_flags + [
  '-fmacro-prefix-map=../library/=',
]

locale_library = static_library(
  'locale',
  files('locale.cpp', 'region.cpp'),
  sources: system_call_generated_headers,
  cpp_args: locale_library_flags + user_cxx_flags + first_party_warning_flags,
  pic: true,
)

locale_shared_library = custom_target(
  'liblocale.so',
  output: ['liblocale.so', 'liblocale.so.dbg'],
  input: [
    locale_library,
    icui18n_shared_library[0],
    icuuc_shared_library[0],
    settings_shared_library[0],
    base_cpp_shared_library[0],
    cxx_shared_library[0],
    base_shared_library[0],
  ],
  build_by_default: true,
  command: [
    link_tool,
    '--ld',
    cross_tools['ld'],
    '--objcopy',
    cross_tools['objcopy'],
    '--output',
    '@OUTPUT0@',
    '--debug-output',
    '@OUTPUT1@',
    '--style',
    'shared',
    '--',
    '-shared',
    '-soname',
    'liblocale.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '@INPUT3@',
    '@INPUT4@',
    '@INPUT5@',
    '@INPUT6@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'locale': locale_shared_library[0]}
user_library_schemas += {'locale': []}
user_library_requires += {'locale': ['icui18n', 'settings']}

# Formatting and collation on the build machine, over the installed data.
locale_test = executable(
  'locale-test',
  files('locale.cpp', 'locale_test.cpp'),
  native: true,
  link_with: [icu_i18n_native_library, icu_common_native_library],
  cpp_args: ['-std=gnu++23', '-I' + src_root / 'user-include', '-I' + src_root / 'common-include'] + icu_public_flags + [
    '-DU_STATIC_IMPLEMENTATION',
  ] + first_party_warning_flags,
)
test('locales', locale_test, env: {'ICU_DATA': icu_data_directory})
