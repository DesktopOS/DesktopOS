# The library from the unmodified submodule, the sources upstream's CMake build names, with dav1d as
# its one codec: it reads AVIF images and writes none. Without a system libyuv it builds the subset
# of libyuv upstream carries for scaling and planar copies, as upstream's CMake build does. See
# README.md.
libavif_root = src_root / 'external' / 'libavif'
libavif_version = '1.4.2'
libavif_include = ['-I' + libavif_root / 'include']
libavif_library = static_library(
  'avif',
  files(
    '../../external/libavif/src/alpha.c',
    '../../external/libavif/src/avif.c',
    '../../external/libavif/src/codec_dav1d.c',
    '../../external/libavif/src/colr.c',
    '../../external/libavif/src/colrconvert.c',
    '../../external/libavif/src/diag.c',
    '../../external/libavif/src/exif.c',
    '../../external/libavif/src/gainmap.c',
    '../../external/libavif/src/io.c',
    '../../external/libavif/src/mem.c',
    '../../external/libavif/src/obu.c',
    '../../external/libavif/src/properties.c',
    '../../external/libavif/src/rawdata.c',
    '../../external/libavif/src/read.c',
    '../../external/libavif/src/reformat.c',
    '../../external/libavif/src/reformat_libsharpyuv.c',
    '../../external/libavif/src/reformat_libyuv.c',
    '../../external/libavif/src/sampletransform.c',
    '../../external/libavif/src/scale.c',
    '../../external/libavif/src/stream.c',
    '../../external/libavif/src/utils.c',
    '../../external/libavif/src/write.c',
    '../../external/libavif/third_party/libyuv/source/planar_functions.c',
    '../../external/libavif/third_party/libyuv/source/row_common.c',
    '../../external/libavif/third_party/libyuv/source/scale.c',
    '../../external/libavif/third_party/libyuv/source/scale_any.c',
    '../../external/libavif/third_party/libyuv/source/scale_common.c',
  ),
  # AVIF_DLL with AVIF_BUILDING_SHARED_LIBS gives the API default visibility; the rest is hidden.
  c_args: user_flags + user_include + libavif_include + dav1d_include + [
    '-I' + libavif_root / 'third_party' / 'libyuv' / 'include',
    '-fvisibility=hidden',
    '-DAVIF_DLL',
    '-DAVIF_BUILDING_SHARED_LIBS',
    '-DAVIF_CODEC_DAV1D=1',
    '-Wno-unused-parameter',
  ],
  pic: true,
)
libavif_sdk_headers = ['avif/avif.h=' + libavif_root / 'include' / 'avif' / 'avif.h']
