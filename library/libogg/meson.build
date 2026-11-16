# libogg.so from the archive ports/libogg compiled. See ports/libogg/README.md.
libogg_shared_library = custom_target(
  'libogg.so',
  output: ['libogg.so', 'libogg.so.dbg'],
  input: [
    libogg_library,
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
    'libogg.so',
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

user_libraries += {'libogg': libogg_shared_library[0]}
user_library_schemas += {'libogg': []}
