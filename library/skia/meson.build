skia_library = static_library(
  'skia',
  skia_sources + files('../../ports/skia/vulkan.cpp'),
  cpp_args: user_flags + user_include + user_cxx_flags + skia_flags + [
    '-fvisibility=hidden',
    '-DSKIA_DLL',
    '-DSKIA_IMPLEMENTATION=1',
  ],
  pic: true,
)
skia_link_inputs = [skia_library]
if arch == 'x86_64'
  skia_ml3 = static_library(
    'skia-ml3',
    files('../../external/skia/src/opts/SkOpts_ml3.cpp'),
    cpp_args: user_flags + user_include + user_cxx_flags + skia_flags + ['-march=x86-64-v3', '-fvisibility=hidden'],
    pic: true,
  )
  skia_link_inputs += skia_ml3
endif
skia_shared_library = custom_target(
  'libskia.so',
  output: ['libskia.so', 'libskia.so.dbg'],
  input: skia_link_inputs + [cxx_shared_library[0], base_shared_library[0]],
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
    'libskia.so',
    '--no-undefined',
    '--whole-archive',
    '@INPUT0@',
    '--no-whole-archive',
    '@INPUT1@',
  ] + (
    arch == 'x86_64' ? ['@INPUT2@', '@INPUT3@'] : ['@INPUT2@']
  ) + ['-z', 'max-page-size=0x1000', '--eh-frame-hdr'],
)
user_libraries += {'skia': skia_shared_library[0]}
user_library_schemas += {'skia': []}
