skia_library = static_library(
  'skia',
  skia_sources + skia_codec_sources + files('../../ports/skia/vulkan.cpp'),
  cpp_args: user_flags + user_include + user_cxx_flags + skia_flags + skia_codec_flags + zlib_include + libpng_include + libjpeg_include + [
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
# The PNG and JPEG decoders call into libpng and libjpeg.
skia_link_libraries = [
  libpng_shared_library[0],
  libjpeg_shared_library[0],
  cxx_shared_library[0],
  base_shared_library[0],
]
skia_link_rest = []
foreach index : range(1, skia_link_inputs.length() + skia_link_libraries.length())
  skia_link_rest += '@INPUT' + index.to_string() + '@'
endforeach
skia_shared_library = custom_target(
  'libskia.so',
  output: ['libskia.so', 'libskia.so.dbg'],
  input: skia_link_inputs + skia_link_libraries,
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
  ] + skia_link_rest + ['-z', 'max-page-size=0x1000', '--eh-frame-hdr'],
)
user_libraries += {'skia': skia_shared_library[0]}
user_library_schemas += {'skia': []}
user_library_requires += {'skia': ['libpng', 'libjpeg']}
