# libvpx.so from the archive ports/libvpx compiled, exporting libvpx's API, the names libvpx.map
# says. See ports/libvpx/README.md.
libvpx_shared_library = custom_target(
  'libvpx.so',
  output: ['libvpx.so', 'libvpx.so.dbg'],
  input: [
    libvpx_library,
    base_shared_library[0],
    compiler_rt_library,
  ],
  depend_files: libvpx_exports,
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
    'libvpx.so',
    '--no-undefined',
    '--version-script',
    libvpx_exports,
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

user_libraries += {'libvpx': libvpx_shared_library[0]}
user_library_schemas += {'libvpx': []}
