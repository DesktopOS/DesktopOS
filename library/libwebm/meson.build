# libwebm.so from the archive ports/libwebm compiled: mkvparser's classes, which upstream's own
# builds export as this does. See ports/libwebm/README.md.
libwebm_shared_library = custom_target(
  'libwebm.so',
  output: ['libwebm.so', 'libwebm.so.dbg'],
  input: [
    libwebm_library,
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
    'libwebm.so',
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

user_libraries += {'libwebm': libwebm_shared_library[0]}
user_library_schemas += {'libwebm': []}
