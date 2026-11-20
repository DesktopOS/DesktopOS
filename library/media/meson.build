# The media engine: user-include/media, compiled into Previewer, which alone parses media files,
# rather than shared. See README.md.
#
# media_reading_sources are the containers and drawing, which need nothing but the C++ library and
# are checked on the build machine; media_sources add the decoders, over libavcdec, libhevcdec,
# libvpx, libfdk-aac, libdav1d and libopus, with media_archives.
media_reading_sources = files('adts.cpp', 'container.cpp', 'draw.cpp', 'matroska.cpp', 'mp4.cpp')
media_sources = media_reading_sources + files('audio.cpp', 'video.cpp', 'vpx.cpp')
media_libraries = ['libavc', 'libhevc', 'libvpx', 'libwebm', 'fdk-aac', 'dav1d', 'opus', 'libvorbis']
media_include = fdk_aac_include + dav1d_include + libwebm_include + libvorbis_include + libogg_include + [
  '-I' + opus_root / 'include',
  '-I' + libvpx_root,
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
media_test = executable(
  'media-test',
  files('media_test.cpp') + media_reading_sources,
  link_with: media_webm_native,
  native: true,
  cpp_args: [
    '-std=gnu++23',
    '-I' + meson.project_source_root() / 'user-include',
    '-I' + libwebm_root,
    '-DTEST_DATA="' + meson.project_source_root() / 'external/chromium/media/test/data' + '"',
  ] + first_party_warning_flags,
)
test('media containers', media_test)

# Chromium's video decoders and parsers (external/chromium), compiled unmodified against the
# compatibility layer in chromium/, which gives them what they include from Chromium's base, ui/gfx
# and media/base. See chromium/README.md.
chromium_root = src_root / 'external' / 'chromium'
media_chromium_include = [
  '-I' + meson.current_source_dir() / 'chromium' / 'include',
  '-I' + chromium_root,
]
# Imported code, compiled with its own warnings, as Chromium compiles it.
media_chromium_flags = media_chromium_include + ['-w']
media_chromium_sources = files(
  'chromium/logging.cpp',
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

# Chromium's own tests of the decoders, which drive them through a fake accelerator, and of the
# parsers, on the build machine.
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
  ),
  link_with: [media_chromium_native, googletest_native_library],
  native: true,
  cpp_args: ['-std=gnu++23', '-I' + meson.current_source_dir() / 'chromium' / 'testing'] + media_chromium_flags + googletest_flags + [
    '-DTEST_DATA="' + chromium_root / 'media/test/data' + '"',
  ],
  build_by_default: false,
)
test('Chromium video decoders', media_chromium_test)
