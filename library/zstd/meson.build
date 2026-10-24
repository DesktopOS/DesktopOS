# libzstd.so from the archive ports/zstd compiled. Upstream marks its API ZSTDLIB_API and ZDICTLIB_API,
# which keep default visibility; everything else is hidden.
zstd_shared_library = custom_target(
  'libzstd.so',
  output: ['libzstd.so', 'libzstd.so.dbg'],
  input: [zstd_library, base_shared_library[0], compiler_rt_library],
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
    'libzstd.so',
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

user_libraries += {'libzstd': zstd_shared_library[0]}
user_library_schemas += {'libzstd': []}
