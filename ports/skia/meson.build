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
skia_sources = files(
  run_command(
    find_program('python3'),
    files('../../tools/skia-sources.py'),
    skia_root,
    skia_source_lists,
    check: true,
  ).stdout().strip().split('\n'),
)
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
  '-DSK_CODEC_DECODES_BMP',
  '-DSK_CODEC_DECODES_WBMP',
  '-DSK_GRAPHITE',
  '-DSK_VULKAN',
  '-I' + skia_root,
  '-I' + skia_root / 'include' / 'third_party' / 'vulkan',
]
# The PNG (with ICO) and JPEG decoders, over the ports of libpng and libjpeg-turbo. Upstream's
# png_decode_libpng and jpeg_decode targets in BUILD.gn name these files, without JPEG gain maps.
# Only the target library has them: the host build has no libpng or libjpeg-turbo.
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
)
skia_codec_flags = [
  '-DSK_CODEC_DECODES_ICO',
  '-DSK_CODEC_DECODES_JPEG',
  '-DSK_CODEC_DECODES_PNG',
  '-DSK_CODEC_DECODES_PNG_WITH_LIBPNG',
]
# Skia's Vulkan memory allocator is AMD's VMA, at the revision Skia's DEPS pins. Its headers are
# private to the Skia build; clients reach it through ports/skia/vulkan.cpp.
skia_flags = ['-std=c++20', '-O3'] + skia_public_flags + [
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
skia_native_library = static_library(
  'skia-native',
  skia_native_sources,
  cpp_args: skia_flags,
  link_whole: skia_native_parts,
  native: true,
)
