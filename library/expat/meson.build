# libexpat.so from the archive ports/expat compiled. See ports/expat/README.md.
expat_shared_library = custom_target(
  'libexpat.so',
  output: ['libexpat.so', 'libexpat.so.dbg'],
  input: [
    expat_library,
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
    'libexpat.so',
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

user_libraries += {'expat': expat_shared_library[0]}
user_library_schemas += {'expat': []}
