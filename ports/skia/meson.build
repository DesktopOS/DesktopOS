skia_root = src_root / 'external' / 'skia'
skia_source_lists = files(
  '../../external/skia/gn/core.gni',
  '../../external/skia/gn/effects.gni',
  '../../external/skia/gn/effects_imagefilters.gni',
  '../../external/skia/gn/utils.gni',
  '../../external/skia/gn/sksl.gni',
  '../../external/skia/gn/ports.gni',
  '../../external/skia/gn/pathops.gni',
  '../../external/skia/gn/codec.gni',
  '../../external/skia/gn/gpu.gni',
  '../../external/skia/gn/graphite.gni',
)
skia_upstream_sources = files(
  run_command(
    find_program('python3'),
    files('../../tools/skia-sources.py'),
    skia_root,
    skia_source_lists,
    check: true,
  ).stdout().strip().split('\n'),
)
# Upstream files built from patched copies in place of the originals: patched/ mirrors
# external/skia, and its build is searched for headers first. See README.md, Patches.
skia_patch_program = find_program('patch')
skia_patched_root = meson.current_build_dir() / 'patched'
skia_patched_sources = []
subdir('patched/src/gpu/graphite/vk')
subdir('patched/src/codec')
skia_patched_paths = []
foreach patched : skia_patched_sources
  skia_patched_paths += patched.full_path().replace(skia_patched_root, '')
endforeach
skia_sources = skia_patched_sources
foreach source : skia_upstream_sources
  if source.full_path().replace(skia_root, '') not in skia_patched_paths
    skia_sources += source
  endif
endforeach
# The same raster implementation and pixel order on host and target. Baseline
# SIMD remains enabled (NEON / SSE2); higher x86 dispatch is added separately.
skia_public_flags = [
  '-DSK_RELEASE',
  '-DSK_BUILD_FOR_UNIX',
  '-DSK_R32_SHIFT=16',
  '-DSK_DISABLE_TRACING',
  '-DSK_DISABLE_EFFECT_DESERIALIZATION',
  '-DSKCMS_DISABLE_HSW',
  '-DSKCMS_DISABLE_SKX',
  # skcms's API is exported from libskia.so, for the compositor's display profiles.
  '-DSKCMS_DLL',
  '-DSK_CODEC_DECODES_BMP',
  '-DSK_CODEC_DECODES_WBMP',
  # Glyphs' coverage is corrected for the text's color; see README.md, Coverage.
  '-DSK_GAMMA_APPLY_TO_A8',
  '-DSK_GAMMA_EXPONENT=1.8',
  '-DSK_GAMMA_CONTRAST=1.0',
  '-DSK_GRAPHITE',
  '-DSK_VULKAN',
  '-I' + skia_root,
  '-I' + skia_root / 'include' / 'third_party' / 'vulkan',
]
# The PNG (with ICO), JPEG, WebP, AVIF and GIF decoders, over the ports of libpng, libjpeg-turbo,
# libwebp and libavif, and Wuffs. Upstream's png_decode_libpng, jpeg_decode, webp_decode, crabbyavif and
# wuffs targets in BUILD.gn name these files, without JPEG gain maps. Only the target library has them: the host build has
# none of those libraries.
skia_codec_sources = files(
  '../../external/skia/src/codec/SkIcoCodec.cpp',
  '../../external/skia/src/codec/SkJpegCodec.cpp',
  '../../external/skia/src/codec/SkJpegDecoderMgr.cpp',
  '../../external/skia/src/codec/SkJpegMetadataDecoderImpl.cpp',
  '../../external/skia/src/codec/SkJpegSourceMgr.cpp',
  '../../external/skia/src/codec/SkJpegUtility.cpp',
  '../../external/skia/src/codec/SkPngCodec.cpp',
  '../../external/skia/src/codec/SkPngCodecBase.cpp',
  '../../external/skia/src/codec/SkPngCompositeChunkReader.cpp',
  '../../external/skia/src/codec/SkWebpCodec.cpp',
  '../../external/skia/src/codec/SkWuffsCodec.cpp',
) + skia_patched_codec_sources
# The PNG encoder, over libpng too, which BUILD.gn's png_encode_common and png_encode_libpng name. It
# takes the place of the stub the source lists give, which the host build keeps.
skia_encoder_sources = files(
  '../../external/skia/src/encode/SkPngEncoderBase.cpp',
  '../../external/skia/src/encode/SkPngEncoderImpl.cpp',
)
skia_target_sources = []
foreach source : skia_sources
  if not source.full_path().endswith('/SkPngEncoder_none.cpp')
    skia_target_sources += source
  endif
endforeach
skia_codec_flags = [
  # CrabbyAvif's API over libavif, which the AVIF decoder is written against. See README.md, Patches.
  '-I' + meson.current_source_dir() / 'crabbyavif',
  '-DSK_CODEC_ENCODES_PNG',
  '-DSK_CODEC_ENCODES_PNG_WITH_LIBPNG',
  '-DSK_CODEC_DECODES_ICO',
  '-DSK_CODEC_DECODES_JPEG',
  '-DSK_CODEC_DECODES_PNG',
  '-DSK_CODEC_DECODES_PNG_WITH_LIBPNG',
  '-DSK_CODEC_DECODES_WEBP',
  '-DSK_CODEC_DECODES_AVIF',
  '-DSK_CODEC_DECODES_GIF',
  '-DSK_HAS_WUFFS_LIBRARY',
  '-I' + src_root / 'external' / 'wuffs' / 'release' / 'c',
]
# GIF is decoded by Wuffs, which ships as one file of C holding every codec it has; these defines
# compile the GIF decoder and what it needs, as upstream's third_party/wuffs/BUILD.gn does. It is
# compiled into libskia.so, which is its only user.
skia_wuffs_sources = files('../../external/wuffs/release/c/wuffs-v0.3.c')
skia_wuffs_flags = [
  '-DWUFFS_IMPLEMENTATION',
  '-DWUFFS_CONFIG__MODULES',
  '-DWUFFS_CONFIG__MODULE__BASE',
  '-DWUFFS_CONFIG__MODULE__GIF',
  '-DWUFFS_CONFIG__MODULE__LZW',
]
# The text stack: FreeType typefaces, a font manager over the installed fonts (fonts.cpp), SkShaper
# over HarfBuzz, SkUnicode over ICU and SkParagraph. See library/text.md. The public defines are what
# a client of the modules needs; SKSHAPER_DLL and SKUNICODE_DLL make their APIs visible.
skia_text_public_flags = [
  '-DSK_TYPEFACE_FACTORY_FREETYPE',
  '-DSK_SHAPER_PRIMITIVE_AVAILABLE',
  '-DSK_SHAPER_HARFBUZZ_AVAILABLE',
  '-DSK_SHAPER_UNICODE_AVAILABLE',
  '-DSK_UNICODE_AVAILABLE',
  '-DSK_UNICODE_ICU_IMPLEMENTATION',
  '-DSK_ENABLE_PARAGRAPH',
  '-DSKSHAPER_DLL',
  '-DSKUNICODE_DLL',
]
skia_public_flags += skia_text_public_flags

# SkParagraph's classes carry no export annotation, so its sources are built apart and with default
# visibility, which exports them; the rest of the stack is hidden apart from its APIs.
skia_text_sources = []
skia_paragraph_sources = []
foreach source : run_command(
  find_program('python3'),
  files('../../tools/skia-sources.py'),
  skia_root,
  '--text',
  check: true,
).stdout().strip().split('\n')
  if source.contains('/modules/skparagraph/')
    skia_paragraph_sources += files(source)
  else
    skia_text_sources += files(source)
  endif
endforeach
skia_text_sources += files('fonts.cpp')

# The SVG renderer: Skia's SVG module, its XML parser over Expat and the resources module it asks
# for images and fonts through, compiled into the target library only, as the decoders are. Previewer
# draws SVG files with it. Text in an SVG is shaped by the text stack above.
skia_svg_sources = files(
  run_command(
    find_program('python3'),
    files('../../tools/skia-sources.py'),
    skia_root,
    '--svg',
    check: true,
  ).stdout().strip().split('\n'),
)

# FreeType's headers without FT2_BUILD_LIBRARY, which only its own sources take. ICU's renaming stays
# on, unlike Skia's bundled build, since this ICU is built with it.
skia_text_flags = harfbuzz_include + icu_public_flags + freetype_include + [
  '-DFT_CONFIG_OPTIONS_H=<ftoption.h>',
  '-DFT_CONFIG_MODULES_H=<ftmodule.h>',
  '-DSKSHAPER_IMPLEMENTATION=1',
  '-DSKUNICODE_IMPLEMENTATION=1',
  '-I' + src_root / 'user-include',
]

# Skia's Vulkan memory allocator is AMD's VMA, at the revision Skia's DEPS pins. Its headers are
# private to the Skia build; clients reach it through ports/skia/vulkan.cpp.
skia_flags = ['-std=c++20', '-O3', '-I' + skia_patched_root] + skia_public_flags + [
  '-I' + skia_root / 'src' / 'gpu' / 'vk' / 'vulkanmemoryallocator',
  '-I' + src_root / 'external' / 'vulkanmemoryallocator' / 'include',
]
skia_native_sources = []
foreach source : skia_sources
  if not source.full_path().endswith('/SkMemory_malloc.cpp')
    skia_native_sources += source
  endif
endforeach
skia_native_memory = static_library(
  'skia-native-memory',
  files('../../external/skia/src/ports/SkMemory_malloc.cpp'),
  cpp_args: skia_flags + (
    build_machine.system() == 'darwin' ? ['-USK_BUILD_FOR_UNIX', '-DSK_BUILD_FOR_MAC'] : []
  ),
  native: true,
)
skia_native_parts = [skia_native_memory]
if build_machine.cpu_family() == 'x86_64'
  skia_native_parts += static_library(
    'skia-native-ml3',
    files('../../external/skia/src/opts/SkOpts_ml3.cpp'),
    cpp_args: skia_flags + ['-march=x86-64-v3'],
    native: true,
  )
endif
skia_native_parts += static_library(
  'skia-native-text',
  skia_text_sources + skia_paragraph_sources,
  sources: [freetype_ftmodule_h],
  cpp_args: skia_flags + skia_text_flags,
  native: true,
)
skia_native_library = static_library(
  'skia-native',
  skia_native_sources,
  cpp_args: skia_flags,
  link_whole: skia_native_parts,
  link_with: [freetype_native_library, harfbuzz_native_library, icu_common_native_library],
  native: true,
)

# Run at build time over the fonts the system image installs; see fonts.cpp.
skia_font_index_tool = executable(
  'skia-font-index',
  files('font_index.cpp'),
  link_with: skia_native_library,
  cpp_args: skia_flags + ['-I' + src_root / 'user-include'] + first_party_warning_flags,
  native: true,
)

skia_text_test = executable(
  'skia-text-test',
  files('text_test.cpp'),
  link_with: skia_native_library,
  cpp_args: skia_flags + [
    '-I' + src_root / 'user-include',
    '-DFONT_DIRECTORY="' + src_root / 'fonts' + '"',
  ] + first_party_warning_flags,
  native: true,
)
test('skia text', skia_text_test, env: {'ICU_DATA': icu_data_directory})
