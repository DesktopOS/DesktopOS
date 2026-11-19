# libfdk-aac.so from the archive ports/fdk-aac compiled. Upstream's own builds export every external
# name, as this does. See ports/fdk-aac/README.md.
fdk_aac_shared_library = custom_target(
  'libfdk-aac.so',
  output: ['libfdk-aac.so', 'libfdk-aac.so.dbg'],
  input: [
    fdk_aac_library,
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
    'libfdk-aac.so',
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

user_libraries += {'fdk-aac': fdk_aac_shared_library[0]}
user_library_schemas += {'fdk-aac': []}
