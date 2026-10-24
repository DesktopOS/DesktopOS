# libopus.so from the archive ports/opus compiled. Upstream marks its API OPUS_EXPORT, which keeps
# default visibility; everything else is hidden.
opus_shared_library = custom_target(
  'libopus.so',
  output: ['libopus.so', 'libopus.so.dbg'],
  input: [opus_library, base_shared_library[0], compiler_rt_library],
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
    'libopus.so',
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

user_libraries += {'opus': opus_shared_library[0]}
user_library_schemas += {'opus': []}
