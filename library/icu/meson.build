# ICU's common and internationalization libraries; see ports/icu/README.md.
icuuc_shared_library = custom_target(
  'libicuuc.so',
  output: ['libicuuc.so', 'libicuuc.so.dbg'],
  input: [icu_common_library, cxx_shared_library[0], base_shared_library[0]],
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
    'libicuuc.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'icuuc': icuuc_shared_library[0]}
user_library_schemas += {'icuuc': []}

icui18n_shared_library = custom_target(
  'libicui18n.so',
  output: ['libicui18n.so', 'libicui18n.so.dbg'],
  input: [icu_i18n_library, icuuc_shared_library[0], cxx_shared_library[0], base_shared_library[0]],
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
    'libicui18n.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '@INPUT3@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)

user_libraries += {'icui18n': icui18n_shared_library[0]}
user_library_schemas += {'icui18n': []}
user_library_requires += {'icui18n': ['icuuc']}
