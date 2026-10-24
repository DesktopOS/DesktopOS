# libavif.so from the archive ports/libavif compiled, linking libdav1d.so for its AV1 decoding.
# Upstream marks its API AVIF_API, which keeps default visibility; everything else is hidden.
libavif_shared_library = custom_target(
  'libavif.so',
  output: ['libavif.so', 'libavif.so.dbg'],
  input: [libavif_library, dav1d_shared_library[0], base_shared_library[0], compiler_rt_library],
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
    'libavif.so',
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

user_libraries += {'libavif': libavif_shared_library[0]}
user_library_schemas += {'libavif': []}
