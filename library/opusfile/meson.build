# libopusfile.so from the archive ports/opusfile compiled, over libopus.so and libogg.so. See
# ports/opusfile/README.md.
opusfile_shared_library = custom_target(
  'libopusfile.so',
  output: ['libopusfile.so', 'libopusfile.so.dbg'],
  input: [
    opusfile_library,
    opus_shared_library[0],
    libogg_shared_library[0],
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
    'libopusfile.so',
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

user_libraries += {'opusfile': opusfile_shared_library[0]}
user_library_schemas += {'opusfile': []}
