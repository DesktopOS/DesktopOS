# liblzma.so from the archive ports/xz compiled. See ports/xz/README.md.
xz_shared_library = custom_target(
  'liblzma.so',
  output: ['liblzma.so', 'liblzma.so.dbg'],
  input: [
    xz_library,
    base_shared_library[0],
    compiler_rt_library,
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
    'liblzma.so',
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

user_libraries += {'lzma': xz_shared_library[0]}
user_library_schemas += {'lzma': []}
