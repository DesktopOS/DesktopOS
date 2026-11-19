# libavcdec.so from the archive ports/libavc compiled. Upstream marks nothing for export; this
# exports only the decoder's entry point, as libavcdec.map says. See ports/libavc/README.md.
libavc_shared_library = custom_target(
  'libavcdec.so',
  output: ['libavcdec.so', 'libavcdec.so.dbg'],
  input: [
    libavc_library,
    base_shared_library[0],
    compiler_rt_library,
  ],
  depend_files: libavc_exports,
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
    'libavcdec.so',
    '--no-undefined',
    '--version-script',
    libavc_exports,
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

user_libraries += {'libavc': libavc_shared_library[0]}
user_library_schemas += {'libavc': []}
