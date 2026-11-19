# libhevcdec.so from the archive ports/libhevc compiled. Upstream marks nothing for export; this
# exports only the decoder's entry point, as libhevcdec.map says. See ports/libhevc/README.md.
libhevc_shared_library = custom_target(
  'libhevcdec.so',
  output: ['libhevcdec.so', 'libhevcdec.so.dbg'],
  input: [
    libhevc_library,
    base_shared_library[0],
    compiler_rt_library,
  ],
  depend_files: libhevc_exports,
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
    'libhevcdec.so',
    '--no-undefined',
    '--version-script',
    libhevc_exports,
  ] + libhevc_link_flags + [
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

user_libraries += {'libhevc': libhevc_shared_library[0]}
user_library_schemas += {'libhevc': []}
