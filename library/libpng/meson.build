libpng_shared_library = custom_target(
  'libpng.so',
  output: ['libpng.so', 'libpng.so.dbg'],
  input: [libpng_library, zlib_shared_library[0], base_shared_library[0]],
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
    'libpng.so',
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

user_libraries += {'libpng': libpng_shared_library[0]}
user_library_schemas += {'libpng': []}
user_library_requires += {'libpng': ['zlib']}
