# The media engine: user-include/media, compiled into Previewer, which alone parses media files,
# rather than shared. See README.md.
#
# media_reading_sources are the containers and drawing, which need nothing but the C++ library and
# are checked on the build machine; media_sources add the decoders, over libavcdec, libhevcdec,
# libvpx, libfdk-aac, libdav1d, libopus and libalac and dr_libs' FLAC and MP3 decoders, with
# media_archives, which also hold decoding on the GPU through VA-API with Chromium's decoders (below).
# dr_libs.cpp is dr_libs' implementations, which Previewer's own readers of files use too.
media_reading_sources = files(
  'adts.cpp',
  'ahead.cpp',
  'container.cpp',
  'draw.cpp',
  'matroska.cpp',
  'mp4.cpp',
  'riff.cpp',
)
media_sources = media_reading_sources + files('audio.cpp', 'video.cpp', 'vpx.cpp', 'sounds.cpp', 'dr_libs.cpp')
media_libraries = ['libavc', 'libhevc', 'libvpx', 'libwebm', 'fdk-aac', 'dav1d', 'opus', 'libvorbis', 'alac']
media_include = fdk_aac_include + dav1d_include + libwebm_include + libvorbis_include + libogg_include + alac_include + [
  '-I' + opus_root / 'include',
  '-I' + libvpx_root,
  '-I' + src_root / 'external' / 'dr_libs',
  # As ports/alac builds it.
  '-DTARGET_RT_LITTLE_ENDIAN=1',
]

# The H.264 and HEVC decoders' wrappers, each compiled against its own library's headers alone,
# since the two define the same structures differently, and linked into the program whole.
media_ittiam_flags = user_flags + user_include + user_cxx_flags + user_visibility_flags + user_type_visibility_flags + first_party_warning_flags
media_archives = [
  static_library(
    'media-avc',
    files('avc.cpp'),
    cpp_args: media_ittiam_flags + libavc_include,
    pic: true,
  ),
  static_library(
    'media-hevc',
    files('hevc.cpp'),
    cpp_args: media_ittiam_flags + libhevc_include,
    pic: true,
  ),
]

# libwebm's parser on the build machine, compiled with its own warnings, as the port compiles it.
media_webm_native = static_library(
  'webm-native',
  files('../../external/libwebm/mkvparser/mkvparser.cc'),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + libwebm_root, '-w'],
)
# Its muxer too, for the test alone, which makes films of many clusters with it.
media_webm_muxer_native = static_library(
  'webm-muxer-native',
  files(
    '../../external/libwebm/mkvmuxer/mkvmuxer.cc',
    '../../external/libwebm/mkvmuxer/mkvmuxerutil.cc',
    '../../external/libwebm/mkvmuxer/mkvwriter.cc',
  ),
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + libwebm_root, '-w'],
)
media_test = executable(
  'media-test',
  files('media_test.cpp') + media_reading_sources,
  link_with: [media_webm_native, media_webm_muxer_native],
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + libwebm_root,
    '-DTEST_DATA="' + meson.project_source_root() / 'external/chromium/media/test/data' + '"',
  ] + first_party_warning_flags,
)
test('media containers', media_test)

# The decoders sounds.cpp makes of dr_libs and Apple's ALAC, checked on the build machine: PCM's
# layouts, MP3 and FLAC as Matroska and MP4 carry them, and Apple Lossless that the build's own copy
# of Apple's encoder makes, which this alone builds.
media_alac_native = static_library(
  'alac-native',
  alac_sources + files(
    '../../external/alac/codec/ALACEncoder.cpp',
    '../../external/alac/codec/ag_enc.c',
    '../../external/alac/codec/dp_enc.c',
    '../../external/alac/codec/matrix_enc.c',
  ),
  native: true,
  c_args: alac_include + ['-DTARGET_RT_LITTLE_ENDIAN=1', '-w'],
  cpp_args: ['-std=gnu++23'] + alac_include + ['-DTARGET_RT_LITTLE_ENDIAN=1', '-w'],
)
media_sounds_test = executable(
  'media-sounds-test',
  files('sounds_test.cpp', 'sounds.cpp', 'dr_libs.cpp') + media_reading_sources,
  link_with: [media_webm_native, media_webm_muxer_native, media_alac_native],
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + libwebm_root,
    '-I' + src_root / 'external' / 'dr_libs',
    '-DTARGET_RT_LITTLE_ENDIAN=1',
    '-DTEST_DATA="' + meson.project_source_root() / 'external/chromium/media/test/data' + '"',
  ] + alac_include + first_party_warning_flags,
)
test('media decoders', media_sounds_test)

# libgav1's parser of AV1 streams, from the unmodified submodule: the sources Chromium's build of it
# compiles for its AV1 decoder, none of which decode pictures. libgav1 includes its own headers from
# its root and from src, and its headers read these definitions, Chromium's, so whatever includes
# them is compiled with them too: pictures of up to 10 bits, no logging, no asserts, nothing
# exported, and no Abseil. CHROMIUM has the parser let some nonconforming streams through.
gav1_root = src_root / 'external' / 'libgav1'
media_gav1_defines = [
  '-DCHROMIUM',
  '-DLIBGAV1_ENABLE_LOGGING=0',
  '-DLIBGAV1_MAX_BITDEPTH=10',
  '-DLIBGAV1_PUBLIC=',
  '-DLIBGAV1_THREADPOOL_USE_STD_MUTEX',
  '-DNDEBUG',
]
media_gav1_sources = files(
  gav1_root / 'src/buffer_pool.cc',
  gav1_root / 'src/dsp/constants.cc',
  gav1_root / 'src/frame_buffer.cc',
  gav1_root / 'src/internal_frame_buffer_list.cc',
  gav1_root / 'src/obu_parser.cc',
  gav1_root / 'src/quantizer.cc',
  gav1_root / 'src/status_code.cc',
  gav1_root / 'src/symbol_decoder_context.cc',
  gav1_root / 'src/utils/bit_reader.cc',
  gav1_root / 'src/utils/constants.cc',
  gav1_root / 'src/utils/cpu.cc',
  gav1_root / 'src/utils/logging.cc',
  gav1_root / 'src/utils/raw_bit_reader.cc',
  gav1_root / 'src/utils/segmentation.cc',
  gav1_root / 'src/utils/segmentation_map.cc',
  gav1_root / 'src/warp_prediction.cc',
  gav1_root / 'src/yuv_buffer.cc',
)

# Chromium's video decoders and parsers (external/chromium), compiled unmodified against the
# compatibility layer in chromium/, which gives them what they include from Chromium's base, ui/gfx
# and media/base. See chromium/README.md.
chromium_root = src_root / 'external' / 'chromium'
media_chromium_include = [
  '-I' + meson.current_source_dir() / 'chromium' / 'include',
  '-I' + chromium_root,
  '-I' + gav1_root,
  '-I' + gav1_root / 'src',
] + media_gav1_defines
# Imported code, compiled with its own warnings, as Chromium compiles it.
media_chromium_flags = media_chromium_include + ['-w']
media_chromium_sources = media_gav1_sources + files(
  'chromium/logging.cpp',
  chromium_root / 'media/gpu/av1_decoder.cc',
  chromium_root / 'media/gpu/av1_picture.cc',
  chromium_root / 'media/gpu/codec_picture.cc',
  chromium_root / 'media/gpu/h264_decoder.cc',
  chromium_root / 'media/gpu/h264_dpb.cc',
  chromium_root / 'media/gpu/h265_decoder.cc',
  chromium_root / 'media/gpu/h265_dpb.cc',
  chromium_root / 'media/gpu/vp8_picture.cc',
  chromium_root / 'media/gpu/vp9_decoder.cc',
  chromium_root / 'media/gpu/vp9_picture.cc',
  chromium_root / 'media/gpu/vp9_reference_frame_vector.cc',
  chromium_root / 'media/parsers/h264_bit_reader.cc',
  chromium_root / 'media/parsers/h264_level_limits.cc',
  chromium_root / 'media/parsers/h264_parser.cc',
  chromium_root / 'media/parsers/h264_poc.cc',
  chromium_root / 'media/parsers/h265_nalu_parser.cc',
  chromium_root / 'media/parsers/h265_parser.cc',
  chromium_root / 'media/parsers/h265_poc.cc',
  chromium_root / 'media/parsers/h26x_parser.cc',
  chromium_root / 'media/parsers/vp8_bool_decoder.cc',
  chromium_root / 'media/parsers/vp8_parser.cc',
  chromium_root / 'media/parsers/vp9_parser.cc',
  chromium_root / 'media/parsers/vp9_raw_bits_reader.cc',
  chromium_root / 'media/parsers/vp9_uncompressed_header_parser.cc',
)

# On the target, the decoders and parsers with the VA-API delegates and the wrapper they fill a
# decode context through (chromium/vaapi_wrapper.cpp), and the engine's decoder over them
# (vaapi.cpp), which sees Chromium's headers as system headers. Both are linked into the program
# whole, with libva.
media_chromium_target_flags = user_flags + media_chromium_include + user_include + user_cxx_flags + user_visibility_flags + user_type_visibility_flags + libva_include
media_archives += [
  static_library(
    'media-chromium',
    media_chromium_sources + files(
      'chromium/vaapi_wrapper.cpp',
      chromium_root / 'media/gpu/vaapi/av1_vaapi_video_decoder_delegate.cc',
      chromium_root / 'media/gpu/vaapi/h264_vaapi_video_decoder_delegate.cc',
      chromium_root / 'media/gpu/vaapi/h265_vaapi_video_decoder_delegate.cc',
      chromium_root / 'media/gpu/vaapi/vaapi_common.cc',
      chromium_root / 'media/gpu/vaapi/vaapi_video_decoder_delegate.cc',
      chromium_root / 'media/gpu/vaapi/vp9_vaapi_video_decoder_delegate.cc',
    ) + libva_version_header,
    cpp_args: media_chromium_target_flags + ['-w'],
    pic: true,
  ),
  static_library(
    'media-vaapi',
    files('vaapi.cpp') + libva_version_header,
    cpp_args: user_flags + user_include + user_cxx_flags + user_visibility_flags + user_type_visibility_flags + libva_include + first_party_warning_flags + [
      '-isystem',
      meson.current_source_dir() / 'chromium' / 'include',
      '-isystem',
      chromium_root,
      '-isystem',
      gav1_root,
      '-isystem',
      gav1_root / 'src',
    ] + media_gav1_defines,
    pic: true,
  ),
]
media_libraries += ['libva', 'libva-desktop']

# Chromium's own tests of the decoders, which drive them through a fake accelerator, and of the
# parsers, on the build machine. AV1's read WebM files with the engine's own reader
# (chromium/testing/media/ffmpeg).
media_chromium_native = static_library(
  'media-chromium-native',
  media_chromium_sources,
  native: true,
  cpp_args: ['-std=gnu++23'] + media_chromium_flags,
  build_by_default: false,
)
media_chromium_test = executable(
  'media-chromium-test',
  googletest_main + files(
    chromium_root / 'media/filters/h26x_annex_b_bitstream_builder.cc',
    chromium_root / 'media/gpu/av1_decoder_unittest.cc',
    chromium_root / 'media/gpu/h264_builder.cc',
    chromium_root / 'media/gpu/h264_decoder_unittest.cc',
    chromium_root / 'media/gpu/h265_builder.cc',
    chromium_root / 'media/gpu/h265_decoder_unittest.cc',
    chromium_root / 'media/parsers/h264_bit_reader_unittest.cc',
    chromium_root / 'media/parsers/h264_parser_unittest.cc',
    chromium_root / 'media/parsers/h264_poc_unittest.cc',
    chromium_root / 'media/parsers/h265_nalu_parser_unittest.cc',
    chromium_root / 'media/parsers/h265_parser_unittest.cc',
    chromium_root / 'media/parsers/h265_poc_unittest.cc',
    chromium_root / 'media/parsers/ivf_parser.cc',
    chromium_root / 'media/parsers/vp8_bool_decoder_unittest.cc',
    chromium_root / 'media/parsers/vp8_parser_unittest.cc',
    chromium_root / 'media/parsers/vp9_parser_unittest.cc',
    chromium_root / 'media/parsers/vp9_raw_bits_reader_unittest.cc',
    chromium_root / 'media/parsers/vp9_uncompressed_header_parser_unittest.cc',
  ) + media_reading_sources,
  link_with: [media_chromium_native, googletest_native_library, media_webm_native],
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + meson.current_source_dir() / 'chromium' / 'testing'] + media_chromium_flags + googletest_flags + [
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + libwebm_root,
    '-DTEST_DATA="' + chromium_root / 'media/test/data' + '"',
  ],
  build_by_default: false,
)
# All but the test of adaptive tone mapping's messages, which the system does not read.
test(
  'Chromium video decoders',
  media_chromium_test,
  args: ['--gtest_filter=-AV1DecoderTest.DecodeStreamWithAgtmMetadata'],
)

# The protocol between Previewer and a media extension (extensions.md#the-protocol), registered
# here since the schemas are generated before library/ is read; libmediaextension.so, which speaks
# both ends of it, is built from extension/ with the other libraries.
capnp_schemas += {'media_extension': 'library/media/extension/media_extension.capnp'}
