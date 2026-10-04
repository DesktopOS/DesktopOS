drawing_library = static_library(
  'drawing',
  files('text.cpp', 'icons.cpp', 'installed.cpp', 'vulkan.cpp'),
  cpp_args: user_flags + user_visibility_flags + user_type_visibility_flags + user_include + user_cxx_flags + skia_public_flags + first_party_warning_flags,
  pic: true,
)
drawing_shared_library = custom_target(
  'libdrawing.so',
  output: ['libdrawing.so', 'libdrawing.so.dbg'],
  input: [
    drawing_library,
    font_shared_library[0],
    skia_shared_library[0],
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
    'libdrawing.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
    '@INPUT2@',
    '@INPUT3@',
    '@INPUT4@',
    '-z',
    'max-page-size=0x1000',
    '--eh-frame-hdr',
  ],
)
user_libraries += {'drawing': drawing_shared_library[0]}
user_library_schemas += {'drawing': []}
user_library_requires += {'drawing': ['font', 'skia']}
