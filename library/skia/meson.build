skia_library = static_library(
  'skia',
  skia_target_sources + skia_codec_sources + skia_encoder_sources + files('../../ports/skia/vulkan.cpp'),
  cpp_args: user_flags + user_include + user_cxx_flags + skia_flags + skia_codec_flags + zlib_include + libpng_include + libjpeg_include + libwebp_include + libavif_include + [
    '-fvisibility=hidden',
    '-DSKIA_DLL',
    '-DSKIA_IMPLEMENTATION=1',
  ],
  pic: true,
)
skia_text_library = static_library(
  'skia-text',
  skia_text_sources,
  sources: [freetype_ftmodule_h],
  cpp_args: user_flags + user_include + user_cxx_flags + skia_flags + skia_text_flags + [
    '-fvisibility=hidden',
    '-DSKIA_DLL',
    '-DSKIA_IMPLEMENTATION=1',
  ],
  pic: true,
)
skia_paragraph_library = static_library(
  'skia-paragraph',
  skia_paragraph_sources,
  cpp_args: user_flags + user_include + user_cxx_flags + skia_flags + skia_text_flags + ['-DSKIA_DLL'],
  pic: true,
)
skia_wuffs_library = static_library(
  'skia-wuffs',
  skia_wuffs_sources,
  c_args: user_flags + user_include + skia_wuffs_flags + ['-fvisibility=hidden'],
  pic: true,
)
skia_svg_library = static_library(
  'skia-svg',
  skia_svg_sources,
  sources: [freetype_ftmodule_h],
  cpp_args: user_flags + user_include + user_cxx_flags + skia_flags + skia_text_flags + expat_include + [
    '-fvisibility=hidden',
    '-DSKIA_DLL',
    '-DSKIA_IMPLEMENTATION=1',
  ],
  pic: true,
)
skia_link_inputs = [
  skia_library,
  skia_text_library,
  skia_paragraph_library,
  skia_svg_library,
  skia_wuffs_library,
]
if arch == 'x86_64'
  skia_ml3 = static_library(
    'skia-ml3',
    files('../../external/skia/src/opts/SkOpts_ml3.cpp'),
    cpp_args: user_flags + user_include + user_cxx_flags + skia_flags + ['-march=x86-64-v3', '-fvisibility=hidden'],
    pic: true,
  )
  skia_link_inputs += skia_ml3
endif
# The PNG encoder and the PNG, JPEG, WebP and AVIF decoders call into libpng, libjpeg, libwebp and
# libavif.
skia_link_libraries = [
  freetype_library,
  harfbuzz_shared_library[0],
  icuuc_shared_library[0],
  libpng_shared_library[0],
  libjpeg_shared_library[0],
  libwebp_shared_libraries['webp'][0],
  libwebp_shared_libraries['webpdemux'][0],
  libavif_shared_library[0],
  expat_shared_library[0],
  cxx_shared_library[0],
  base_shared_library[0],
]
# The core, text, paragraph and SVG archives go in whole, since much of what they export nothing in
# the library calls; the rest, Wuffs among them, are searched.
skia_link_whole = ['@INPUT0@', '@INPUT1@', '@INPUT2@', '@INPUT3@']
skia_link_rest = []
foreach index : range(4, skia_link_inputs.length() + skia_link_libraries.length())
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
  ] + skia_link_whole + ['--no-whole-archive'] + skia_link_rest + ['-z', 'max-page-size=0x1000', '--eh-frame-hdr'],
)
user_libraries += {'skia': skia_shared_library[0]}
user_library_schemas += {'skia': []}
user_library_requires += {'skia': ['libpng', 'libjpeg', 'harfbuzz', 'icuuc', 'expat']}
