# libdav1d.so from the archive ports/dav1d compiled. Upstream marks its API DAV1D_API, which keeps
# default visibility; everything else is hidden.
dav1d_shared_library = custom_target(
  'libdav1d.so',
  output: ['libdav1d.so', 'libdav1d.so.dbg'],
  input: [dav1d_library, base_shared_library[0], compiler_rt_library],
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
    'libdav1d.so',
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

user_libraries += {'dav1d': dav1d_shared_library[0]}
user_library_schemas += {'dav1d': []}
