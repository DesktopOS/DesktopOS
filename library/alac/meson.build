# libalac.so from the archive ports/alac compiled: the decoder's class and the bit reader it takes,
# which upstream marks nothing of for export, so everything is exported, as its own builds do. See
# ports/alac/README.md.
alac_shared_library = custom_target(
  'libalac.so',
  output: ['libalac.so', 'libalac.so.dbg'],
  input: [
    alac_library,
    cxx_shared_library[0],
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
    'libalac.so',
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

user_libraries += {'alac': alac_shared_library[0]}
user_library_schemas += {'alac': []}
